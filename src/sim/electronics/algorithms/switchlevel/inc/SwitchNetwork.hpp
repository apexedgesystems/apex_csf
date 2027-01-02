#ifndef APEX_SWITCH_NETWORK_HPP
#define APEX_SWITCH_NETWORK_HPP
/**
 * @file SwitchNetwork.hpp
 * @brief A network of on/off transistors evaluated by events, with no matrix and no time step.
 *
 * Every node is high or low. A transistor connects its two channel ends
 * while its gate is high, or, for a P-channel one, while its gate is low.
 * When a node changes, the transistors it gates
 * open or close, and only the nodes they touch are looked at again; this
 * repeats until nothing changes.
 *
 * A node's level is that of its group, the nodes joined to it through
 * closed transistors, decided in this order:
 *
 *   1. low, if any node of the group is held low or has a closed
 *      transistor to ground;
 *   2. high, if any node of the group is held high;
 *   3. high, if any node of the group has a closed transistor to the
 *      supply (a load, or a switched pull-up: either loses to a path to
 *      ground, as in ratioed logic);
 *   4. otherwise the group is floating and keeps its charge: high if the
 *      capacitance of its high nodes exceeds that of its low nodes.
 *
 * Rule 4 is what lets a storage node outweigh the node between two series
 * transistors when they are joined. Because one node is settled at a time,
 * a cross-coupled pair takes one of its two states by itself.
 *
 * Usage:
 * @code
 *   SwitchNetwork net(nodeCount, supplyNode);
 *   net.addSwitch(gate, a, b);          // for every transistor
 *   net.addSwitch(gate, a, b, true);    // a P-channel one
 *   net.setCapacitance(node, farads);   // optional; 1.0 each by default
 *   net.finish();
 *   net.hold(clock, true);
 *   net.settle();
 *   bool q = net.level(node);
 * @endcode
 */

#include <cassert>
#include <cstddef>
#include <cstdint>

#include <bit>
#include <limits>
#include <vector>

namespace sim::electronics::algorithms::switchlevel {

/* ----------------------------- SwitchNetwork ----------------------------- */

class SwitchNetwork {
public:
  using Node = std::uint32_t;
  static constexpr Node GROUND = 0;

  /// Evaluations settle() allows itself for each node of the network.
  static constexpr std::size_t EVALUATIONS_PER_NODE = 200;

  /// The largest capacitance a node takes. A group's charge is a sum over its nodes, and a
  /// node number is 32 bits wide: as many nodes as there are numbers, each of this
  /// capacitance, sum to half of the largest double.
  static constexpr double MAX_CAPACITANCE = std::numeric_limits<double>::max() / 8589934592.0;

  /**
   * @brief An empty network.
   * @param nodeCount Number of nodes, ground (node 0) and the supply included.
   * @param supply The supply node.
   * @pre @p supply is a node of the network other than ground.
   * @note NOT RT-safe: allocates.
   */
  SwitchNetwork(std::size_t nodeCount, Node supply)
      : supply_(supply), nodes_(nodeCount), queue_(std::bit_ceil(nodeCount + 1)),
        mask_(queue_.size() - 1) {
    assert(supply != GROUND && supply < nodeCount);
    for (NodeState& node : nodes_) {
      node.capacitance = 1.0;
    }
  }

  /// A network is moved, not copied. finish() sets aside the room an evaluation works in,
  /// and a copy would come without it and allocate in settle(). A network that has been
  /// moved from is only assigned to or destroyed.
  SwitchNetwork(const SwitchNetwork&) = delete;
  SwitchNetwork& operator=(const SwitchNetwork&) = delete;
  SwitchNetwork(SwitchNetwork&&) noexcept = default;
  SwitchNetwork& operator=(SwitchNetwork&&) noexcept = default;
  ~SwitchNetwork() = default;

  /**
   * @brief Add a transistor: its channel joins @p a and @p b while @p gate is high.
   * @param gate Node that switches the channel.
   * @param a One end of the channel.
   * @param b The other end.
   * @param closesOnLow P-channel: the channel is joined while @p gate is low.
   * @pre The three are nodes of the network, and finish() has not been called.
   * @note NOT RT-safe: allocates.
   */
  void addSwitch(Node gate, Node a, Node b, bool closesOnLow = false) {
    assert(!finished_);
    assert(gate < nodes_.size() && a < nodes_.size() && b < nodes_.size());
    switches_.push_back({gate, a, b, false, closesOnLow});
  }

  /**
   * @brief Set a node's capacitance, the weight of its charge in a floating group.
   * @pre @p node is a node of the network, and @p capacitance is from 0 to MAX_CAPACITANCE.
   */
  void setCapacitance(Node node, double capacitance) noexcept {
    assert(node < nodes_.size());
    assert(capacitance >= 0.0 && capacitance <= MAX_CAPACITANCE);
    nodes_[node].capacitance = capacitance;
  }

  /**
   * @brief Index the transistors and settle the network from every node low.
   * @pre Called once, after the last addSwitch().
   * @note NOT RT-safe: allocates.
   */
  void finish() {
    assert(!finished_);
    finished_ = true;
    for (std::uint32_t s = 0; s < switches_.size(); ++s) {
      const Switch& sw = switches_[s];
      nodes_[sw.gate].gates.push_back(s);
      if (!rail(sw.a) && !rail(sw.b)) {
        nodes_[sw.a].channels.push_back(s);
        nodes_[sw.b].channels.push_back(s);
      }
    }
    group_.reserve(nodes_.size());
    // Every node starts low, which closes the P-channel transistors. The
    // supply is high from the start: what it gates takes that level.
    for (std::uint32_t s = 0; s < switches_.size(); ++s) {
      if (switches_[s].closesOnLow) {
        setSwitch(s, false);
      }
    }
    nodes_[supply_].level = true;
    for (const std::uint32_t s : nodes_[supply_].gates) {
      setSwitch(s, true);
    }
    for (Node node = 0; node < nodes_.size(); ++node) {
      enqueue(node);
    }
    settle();
  }

  /* ----------------------------- Driving ----------------------------- */

  /**
   * @brief Hold a node at a level, as a pin driven from outside.
   *
   * Ground and the supply are what they are: holding one changes nothing.
   *
   * @pre @p node is a node of the network.
   * @note Call settle() afterwards.
   */
  void hold(Node node, bool level) noexcept {
    assert(node < nodes_.size());
    NodeState& state = nodes_[node];
    state.held = true;
    state.heldLevel = level;
    enqueue(node);
  }

  /**
   * @brief Stop holding a node; it keeps its level until something drives it.
   * @pre @p node is a node of the network.
   */
  void release(Node node) noexcept {
    assert(node < nodes_.size());
    nodes_[node].held = false;
    enqueue(node);
  }

  /**
   * @brief Evaluate until nothing changes.
   *
   * Gives up after EVALUATIONS_PER_NODE evaluations for each node of the
   * network. The nodes still waiting stay queued, and the next call goes on
   * from them.
   *
   * @return Whether the network settled; false if nodes were still waiting at the limit.
   * @note RT-safe after finish(): the queue holds each node at most once
   *       and has more slots than there are nodes, so it does not grow.
   */
  bool settle() noexcept { return settle(EVALUATIONS_PER_NODE * nodes_.size()); }

  /**
   * @brief Evaluate until nothing changes, or until @p evaluations nodes have been evaluated.
   *
   * An evaluation takes one node from the queue and settles the group it
   * is joined to: its work grows with the group and with the transistors
   * at the group's nodes. The limit bounds the number of evaluations, not
   * their time.
   *
   * @param evaluations The most evaluations this call makes.
   * @return Whether the network settled: true also when the last evaluation
   *         allowed was the last one needed; false if nodes are still
   *         waiting, which the next call goes on from.
   * @note RT-safe after finish().
   */
  bool settle(std::size_t evaluations) noexcept {
    std::size_t done = 0;
    while (head_ != tail_ && done < evaluations) {
      const Node NODE = queue_[head_];
      head_ = (head_ + 1) & mask_;
      nodes_[NODE].queued = false;
      evaluate(NODE);
      ++done;
    }
    events_ += done;
    if (head_ != tail_) {
      unsettled_ = true;
      return false;
    }
    return true;
  }

  /* ----------------------------- Reading ----------------------------- */

  /**
   * @brief A node's level.
   * @pre @p node is a node of the network.
   */
  [[nodiscard]] bool level(Node node) const noexcept {
    assert(node < nodes_.size());
    return nodes_[node].level;
  }

  /** @brief Node evaluations so far. */
  [[nodiscard]] std::size_t eventCount() const noexcept { return events_; }

  /** @brief Whether any settle() stopped at its limit with nodes still waiting. */
  [[nodiscard]] bool everUnsettled() const noexcept { return unsettled_; }

private:
  struct Switch {
    Node gate;
    Node a;
    Node b;
    bool closed;
    bool closesOnLow; ///< P-channel.
  };

  struct NodeState {
    std::vector<std::uint32_t> gates;    ///< Transistors this node gates.
    std::vector<std::uint32_t> channels; ///< Transistors between this node and another node.
    double capacitance = 1.0;
    /// Stamp of the last group this node was collected into. 64 bits: a
    /// stamp that came round would find a node it has not visited marked
    /// as visited, and leave it out of its group.
    std::uint64_t visit = 0;
    std::uint32_t toGround = 0; ///< Closed transistors from this node to ground.
    std::uint32_t toSupply = 0; ///< Closed transistors from this node to the supply.
    bool level = false;
    bool held = false;
    bool heldLevel = false;
    bool queued = false;
  };

  [[nodiscard]] bool rail(Node node) const noexcept { return node == GROUND || node == supply_; }

  void enqueue(Node node) noexcept {
    if (rail(node) || nodes_[node].queued) {
      return;
    }
    nodes_[node].queued = true;
    // A node waits at most once and the ring has more slots than there
    // are nodes: it is never full, and head and tail meet only when it is
    // empty.
    queue_[tail_] = node;
    tail_ = (tail_ + 1) & mask_;
  }

  /// Give a transistor its gate's level and queue the nodes that feel it
  /// open or close.
  void setSwitch(std::uint32_t index, bool gateLevel) noexcept {
    Switch& sw = switches_[index];
    const bool closed = gateLevel != sw.closesOnLow;
    if (sw.closed == closed) {
      return;
    }
    sw.closed = closed;
    const bool A_RAIL = rail(sw.a);
    const bool B_RAIL = rail(sw.b);
    if (A_RAIL && B_RAIL) {
      return;
    }
    if (A_RAIL || B_RAIL) {
      const Node RAIL = A_RAIL ? sw.a : sw.b;
      NodeState& other = nodes_[A_RAIL ? sw.b : sw.a];
      std::uint32_t& count = (RAIL == GROUND) ? other.toGround : other.toSupply;
      count = closed ? count + 1 : count - 1;
      enqueue(A_RAIL ? sw.b : sw.a);
      return;
    }
    // Closing joins two groups: either end reaches both. Opening may part
    // them: each end has to be looked at.
    enqueue(sw.a);
    if (!closed) {
      enqueue(sw.b);
    }
  }

  /// Settle the group of one node and act on every node whose level changes.
  void evaluate(Node start) noexcept {
    ++stamp_;
    group_.clear();
    group_.push_back(start);
    nodes_[start].visit = stamp_;
    bool low = false;
    bool heldHigh = false;
    bool pulledUp = false;
    double highCharge = 0.0;
    double lowCharge = 0.0;
    for (std::size_t i = 0; i < group_.size(); ++i) {
      const NodeState& node = nodes_[group_[i]];
      if (node.toGround > 0 || (node.held && !node.heldLevel)) {
        low = true;
      }
      if (node.held && node.heldLevel) {
        heldHigh = true;
      }
      if (node.toSupply > 0) {
        pulledUp = true;
      }
      (node.level ? highCharge : lowCharge) += node.capacitance;
      for (const std::uint32_t s : node.channels) {
        const Switch& sw = switches_[s];
        if (!sw.closed) {
          continue;
        }
        const Node OTHER = (sw.a == group_[i]) ? sw.b : sw.a;
        if (nodes_[OTHER].visit != stamp_) {
          nodes_[OTHER].visit = stamp_;
          group_.push_back(OTHER);
        }
      }
    }
    const bool LEVEL = low ? false : (heldHigh || pulledUp || highCharge > lowCharge);
    for (const Node member : group_) {
      NodeState& node = nodes_[member];
      // A held node shows the level it is held at, whatever its group does.
      const bool NEXT = node.held ? node.heldLevel : LEVEL;
      if (node.level == NEXT) {
        continue;
      }
      node.level = NEXT;
      for (const std::uint32_t s : node.gates) {
        setSwitch(s, NEXT);
      }
    }
  }

  Node supply_;
  std::vector<NodeState> nodes_;
  std::vector<Switch> switches_;
  /// Nodes waiting to be evaluated: a ring whose size is a power of two
  /// above the number of nodes.
  std::vector<Node> queue_;
  std::size_t mask_; ///< The ring's size less one.
  std::vector<Node> group_;
  std::size_t head_ = 0; ///< Slot of the node that has waited longest.
  std::size_t tail_ = 0; ///< Slot the next node to wait goes into.
  std::uint64_t stamp_ = 0;
  std::size_t events_ = 0;
  bool unsettled_ = false;
  bool finished_ = false; ///< finish() has indexed the transistors.
};

} // namespace sim::electronics::algorithms::switchlevel

#endif // APEX_SWITCH_NETWORK_HPP

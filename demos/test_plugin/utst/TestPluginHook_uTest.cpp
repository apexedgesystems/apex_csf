/**
 * @file TestPluginHook_uTest.cpp
 * @brief Unit tests for the test plugin's build with a readiness hook.
 *
 * Covers what a reload-under-load run reads from the plugin:
 *   - The hook lasts at least its configured length and counts its run.
 *   - It posts one command to its own component, counted only when the
 *     bus accepts it.
 *   - The posted command is counted again when it is delivered.
 *   - GET_STATS keeps the layout of the builds without a hook.
 */

#define APEX_TEST_PLUGIN_VERSION 3
#define APEX_TEST_PLUGIN_HOOK_US 2000

#include "demos/test_plugin/TestPlugin.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

using system_core::system_component::IInternalBus;
using test::TestPlugin;

namespace {

/// A bus that records command posts and accepts or refuses them all.
class RecordingBus final : public IInternalBus {
public:
  struct Post {
    std::uint32_t src;
    std::uint32_t dst;
    std::uint16_t opcode;
    std::size_t payloadBytes;
  };

  explicit RecordingBus(bool accept) noexcept : accept_(accept) {}

  [[nodiscard]] bool
  postInternalCommand(std::uint32_t srcFullUid, std::uint32_t dstFullUid, std::uint16_t opcode,
                      apex::compat::rospan<std::uint8_t> payload) noexcept override {
    posts.push_back({srcFullUid, dstFullUid, opcode, payload.size()});
    return accept_;
  }

  [[nodiscard]] bool
  postInternalTelemetry(std::uint32_t /*srcFullUid*/, std::uint16_t /*opcode*/,
                        apex::compat::rospan<std::uint8_t> /*payload*/) noexcept override {
    return false;
  }

  [[nodiscard]] std::size_t postMulticastCommand(
      std::uint32_t /*srcFullUid*/, apex::compat::rospan<std::uint32_t> /*dstFullUids*/,
      std::uint16_t /*opcode*/, apex::compat::rospan<std::uint8_t> /*payload*/) noexcept override {
    return 0;
  }

  [[nodiscard]] std::size_t
  postBroadcastCommand(std::uint32_t /*srcFullUid*/, std::uint16_t /*opcode*/,
                       apex::compat::rospan<std::uint8_t> /*payload*/) noexcept override {
    return 0;
  }

  std::vector<Post> posts;

private:
  bool accept_;
};

/// Brings a plugin up the way the loader does: identity, TPRM ingest, init.
bool initialize(TestPlugin& plugin) {
  plugin.setInstanceIndex(0);
  static_cast<void>(plugin.loadTprm({}));
  return plugin.init() == 0;
}

TestPlugin::HookStats getHookStats(TestPlugin& plugin) {
  std::vector<std::uint8_t> response;
  TestPlugin::HookStats stats{};
  stats.runs = 0xFFFFFFFFU;
  if (plugin.handleCommand(TestPlugin::GET_HOOK_STATS, {}, response) == 0 &&
      response.size() == sizeof(stats)) {
    std::memcpy(&stats, response.data(), sizeof(stats));
  }
  return stats;
}

} // namespace

/** @test Without a bus the hook lasts its length, counts the run and posts nothing. */
TEST(DemoTestPluginHookTest, HookLastsItsLengthAndCountsTheRun) {
  TestPlugin plugin;
  ASSERT_TRUE(initialize(plugin));
  EXPECT_EQ(getHookStats(plugin).runs, 0U);

  const std::uint64_t BEFORE_NS = apex::helpers::cpu::getMonotonicNs();
  plugin.onBusReady();
  const std::uint64_t ELAPSED_NS = apex::helpers::cpu::getMonotonicNs() - BEFORE_NS;

  EXPECT_GE(ELAPSED_NS, static_cast<std::uint64_t>(TestPlugin::HOOK_US) * 1000U);
  const TestPlugin::HookStats STATS = getHookStats(plugin);
  EXPECT_EQ(STATS.runs, 1U);
  EXPECT_GE(STATS.lastUs, TestPlugin::HOOK_US);
  EXPECT_EQ(STATS.posted, 0U);
  EXPECT_EQ(STATS.delivered, 0U);
}

/** @test The hook posts one HOOK_MARK from its own component to itself. */
TEST(DemoTestPluginHookTest, HookPostsOneCommandToItsOwnComponent) {
  TestPlugin plugin;
  ASSERT_TRUE(initialize(plugin));
  RecordingBus bus(true);
  plugin.setInternalBus(&bus);

  plugin.onBusReady();

  ASSERT_EQ(bus.posts.size(), 1U);
  EXPECT_EQ(bus.posts[0].src, plugin.fullUid());
  EXPECT_EQ(bus.posts[0].dst, plugin.fullUid());
  EXPECT_EQ(bus.posts[0].dst, 0x00FA00U);
  EXPECT_EQ(bus.posts[0].opcode, TestPlugin::HOOK_MARK);
  EXPECT_EQ(bus.posts[0].payloadBytes, 0U);
  EXPECT_EQ(getHookStats(plugin).posted, 1U);
  EXPECT_EQ(getHookStats(plugin).runs, 1U);
}

/** @test A post the bus refuses is a run with no post. */
TEST(DemoTestPluginHookTest, RefusedPostIsNotCounted) {
  TestPlugin plugin;
  ASSERT_TRUE(initialize(plugin));
  RecordingBus bus(false);
  plugin.setInternalBus(&bus);

  plugin.onBusReady();
  plugin.onBusReady();

  EXPECT_EQ(bus.posts.size(), 2U);
  const TestPlugin::HookStats STATS = getHookStats(plugin);
  EXPECT_EQ(STATS.runs, 2U);
  EXPECT_EQ(STATS.posted, 0U);
}

/** @test A delivered HOOK_MARK is counted and answers with no payload. */
TEST(DemoTestPluginHookTest, DeliveredMarkIsCounted) {
  TestPlugin plugin;
  ASSERT_TRUE(initialize(plugin));

  std::vector<std::uint8_t> response;
  EXPECT_EQ(plugin.handleCommand(TestPlugin::HOOK_MARK, {}, response), 0);
  EXPECT_TRUE(response.empty());
  EXPECT_EQ(plugin.handleCommand(TestPlugin::HOOK_MARK, {}, response), 0);

  const TestPlugin::HookStats STATS = getHookStats(plugin);
  EXPECT_EQ(STATS.delivered, 2U);
  EXPECT_EQ(STATS.runs, 0U);
}

/** @test GET_STATS has the layout of the builds without a hook. */
TEST(DemoTestPluginHookTest, GetStatsKeepsItsLayout) {
  TestPlugin plugin;
  ASSERT_TRUE(initialize(plugin));
  static_cast<void>(plugin.tick());

  std::vector<std::uint8_t> response;
  ASSERT_EQ(plugin.handleCommand(TestPlugin::GET_STATS, {}, response), 0);
  ASSERT_EQ(response.size(), 2U * sizeof(std::uint32_t));
  std::uint32_t version = 0;
  std::uint32_t ticks = 0;
  std::memcpy(&version, response.data(), sizeof(version));
  std::memcpy(&ticks, response.data() + sizeof(version), sizeof(ticks));
  EXPECT_EQ(version, 3U);
  EXPECT_EQ(ticks, 1U);
}

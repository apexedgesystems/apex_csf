/**
 * @file BufferPool_uTest.cpp
 * @brief Unit tests for BufferPool.
 */

#include "src/system/core/components/interface/apex/inc/BufferPool.hpp"
#include "src/system/core/components/interface/apex/inc/MessageBuffer.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <algorithm>
#include <array>

#include <atomic>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using system_core::interface::BufferPool;
using system_core::interface::MessageBuffer;

/* ----------------------------- Default Construction ----------------------------- */

/** @test Default construction creates pool with default parameters. */
TEST(BufferPool, DefaultConstruction) {
  BufferPool pool;

  EXPECT_EQ(pool.size(), system_core::interface::DEFAULT_BUFFER_POOL_SIZE);
  EXPECT_EQ(pool.available(), system_core::interface::DEFAULT_BUFFER_POOL_SIZE);
  EXPECT_EQ(pool.acquired(), 0);
}

/** @test Custom construction creates pool with specified parameters. */
TEST(BufferPool, CustomConstruction) {
  constexpr std::size_t POOL_SIZE = 64;
  constexpr std::size_t BUFFER_CAPACITY = 2048;

  BufferPool pool(POOL_SIZE, BUFFER_CAPACITY);

  EXPECT_EQ(pool.size(), POOL_SIZE);
  EXPECT_EQ(pool.available(), POOL_SIZE);
  EXPECT_EQ(pool.acquired(), 0);
}

/* ----------------------------- Acquire Tests ----------------------------- */

/** @test Acquire returns valid buffer for valid size. */
TEST(BufferPool, AcquireValidSize) {
  BufferPool pool(16, 1024);

  MessageBuffer* buf = pool.acquire(512);

  ASSERT_NE(buf, nullptr);
  EXPECT_TRUE(buf->isValid());
  EXPECT_GE(buf->capacity, 512);
  EXPECT_EQ(buf->length, 0);

  pool.release(buf);
}

/** @test The size limit is the buffer's capacity exactly: a request for the whole capacity is met
 * with a buffer whose every byte can be written, and a request for one byte more is refused.
 * canFit() draws the same line. Under AddressSanitizer the write of the last byte is checked
 * against the allocation. */
TEST(BufferPool, CapacityIsUsableToItsLastByteAndOneMoreIsRefused) {
  constexpr std::size_t CAPACITY = 1024;
  BufferPool pool(16, CAPACITY);

  MessageBuffer* buf = pool.acquire(CAPACITY);
  ASSERT_NE(buf, nullptr);
  EXPECT_TRUE(buf->canFit(CAPACITY));
  EXPECT_FALSE(buf->canFit(CAPACITY + 1));
  std::memset(buf->data, 0xA5, CAPACITY);
  buf->length = CAPACITY;
  EXPECT_EQ(buf->data[CAPACITY - 1], 0xA5);
  EXPECT_TRUE(pool.release(buf));

  EXPECT_EQ(pool.acquire(CAPACITY + 1), nullptr);
  EXPECT_EQ(pool.acquire(2 * CAPACITY), nullptr);
  EXPECT_EQ(pool.available(), 16U);
}

/** @test A released buffer reaches its next holder with every field of the last use cleared. The
 * pool has one buffer, so the next acquire hands back the same one whatever order the pool
 * reuses buffers in. */
TEST(BufferPool, ReleaseClearsEveryFieldForTheNextHolder) {
  BufferPool pool(1, 1024);

  MessageBuffer* buf = pool.acquire(100);
  ASSERT_NE(buf, nullptr);

  buf->length = 50;
  buf->fullUid = 0x12345678;
  buf->opcode = 0xABCD;
  buf->sequence = 0x1234;
  buf->internalOrigin = true;
  buf->originServerId = 7;
  buf->ackRequested = true;
  buf->status = 3;

  pool.release(buf);

  MessageBuffer* next = pool.acquire(100);
  ASSERT_EQ(next, buf);

  EXPECT_EQ(next->length, 0);
  EXPECT_EQ(next->fullUid, 0);
  EXPECT_EQ(next->opcode, 0);
  EXPECT_EQ(next->sequence, 0);
  EXPECT_FALSE(next->internalOrigin);
  EXPECT_EQ(next->originServerId, 0);
  EXPECT_FALSE(next->ackRequested);
  EXPECT_EQ(next->status, 0);

  pool.release(next);
}

/* ----------------------------- Release Tests ----------------------------- */

/** @test Release returns buffer to pool. */
TEST(BufferPool, ReleaseReturnsToPool) {
  BufferPool pool(16, 1024);

  MessageBuffer* buf = pool.acquire(100);
  ASSERT_NE(buf, nullptr);
  EXPECT_EQ(pool.available(), 15);

  pool.release(buf);
  EXPECT_EQ(pool.available(), 16);
  EXPECT_EQ(pool.acquired(), 0);
}

/** @test A pointer that is not one of the pool's buffers is refused and changes nothing: null,
 * another pool's buffer, a buffer that belongs to no pool, and an address inside the pool's own
 * buffers that is not the start of one. */
TEST(BufferPool, ReleaseOfAPointerThatIsNotThePoolsIsRefused) {
  BufferPool pool(16, 1024);
  BufferPool other(16, 1024);
  MessageBuffer* own = pool.acquire(100);
  MessageBuffer* foreign = other.acquire(100);
  ASSERT_NE(own, nullptr);
  ASSERT_NE(foreign, nullptr);
  std::array<std::uint8_t, 8> bytes{};
  MessageBuffer loose;
  loose.data = bytes.data();
  loose.capacity = bytes.size();
  loose.length = 5;

  EXPECT_FALSE(pool.release(nullptr));
  EXPECT_FALSE(pool.release(foreign));
  EXPECT_FALSE(pool.release(&loose));
  const auto AT = [](MessageBuffer* base, std::ptrdiff_t bytesFrom) {
    return reinterpret_cast<MessageBuffer*>(reinterpret_cast<std::intptr_t>(base) + bytesFrom);
  };
  const auto SIZE = static_cast<std::ptrdiff_t>(sizeof(MessageBuffer));
  for (const std::ptrdiff_t BYTES : {std::ptrdiff_t{1}, std::ptrdiff_t{8}, SIZE / 2, SIZE - 1}) {
    EXPECT_FALSE(pool.release(AT(own, BYTES))) << "offset " << BYTES << " into a buffer";
  }
  EXPECT_EQ(pool.available(), 15U);
  EXPECT_EQ(other.available(), 15U);
  EXPECT_EQ(foreign->getRefCount(), 1U);
  EXPECT_EQ(loose.length, 5U) << "a refused buffer was cleared";
  EXPECT_TRUE(other.release(foreign));

  // With every buffer out, the lowest and highest addresses held bound the array.
  std::vector<MessageBuffer*> held{own};
  while (MessageBuffer* next = pool.acquire(100)) {
    held.push_back(next);
  }
  ASSERT_EQ(held.size(), 16U);
  MessageBuffer* const FIRST = *std::min_element(held.begin(), held.end());
  MessageBuffer* const LAST = *std::max_element(held.begin(), held.end());
  EXPECT_FALSE(pool.release(AT(FIRST, -SIZE)));
  EXPECT_FALSE(pool.release(AT(LAST, SIZE)));
  EXPECT_FALSE(pool.release(AT(LAST, SIZE * 1000)));
  EXPECT_EQ(pool.available(), 0U);
  for (MessageBuffer* each : held) {
    EXPECT_TRUE(pool.release(each));
  }
  EXPECT_EQ(pool.available(), 16U);
}

/** @test Released buffer can be reacquired. */
TEST(BufferPool, ReleaseAndReacquireCycle) {
  BufferPool pool(1, 1024);

  MessageBuffer* buf1 = pool.acquire(100);
  ASSERT_NE(buf1, nullptr);

  const std::uint8_t* originalDataPtr = buf1->data;

  pool.release(buf1);

  MessageBuffer* buf2 = pool.acquire(100);
  ASSERT_NE(buf2, nullptr);

  EXPECT_EQ(buf2->data, originalDataPtr);

  pool.release(buf2);
}

/* ----------------------------- Buffer Validity Tests ----------------------------- */

/** @test Acquired buffer has valid data pointer and capacity. */
TEST(BufferPool, AcquiredBufferIsValid) {
  BufferPool pool(16, 1024);

  MessageBuffer* buf = pool.acquire(512);
  ASSERT_NE(buf, nullptr);

  EXPECT_NE(buf->data, nullptr);
  EXPECT_GE(buf->capacity, 512);
  EXPECT_TRUE(buf->isValid());
  EXPECT_TRUE(buf->canFit(512));
  EXPECT_TRUE(buf->canFit(256));
  EXPECT_FALSE(buf->canFit(2048));

  pool.release(buf);
}

/* ----------------------------- Statistics Tests ----------------------------- */

/** @test Statistics track acquire/release correctly. */
TEST(BufferPool, StatisticsTracking) {
  constexpr std::size_t POOL_SIZE = 10;
  BufferPool pool(POOL_SIZE, 1024);

  EXPECT_EQ(pool.size(), POOL_SIZE);
  EXPECT_EQ(pool.available(), POOL_SIZE);
  EXPECT_EQ(pool.acquired(), 0);

  MessageBuffer* buf1 = pool.acquire(100);
  MessageBuffer* buf2 = pool.acquire(200);
  MessageBuffer* buf3 = pool.acquire(300);

  EXPECT_EQ(pool.available(), 7);
  EXPECT_EQ(pool.acquired(), 3);

  pool.release(buf2);

  EXPECT_EQ(pool.available(), 8);
  EXPECT_EQ(pool.acquired(), 2);

  pool.release(buf1);
  pool.release(buf3);

  EXPECT_EQ(pool.available(), POOL_SIZE);
  EXPECT_EQ(pool.acquired(), 0);
}

/* ----------------------------- Thread Safety Tests ----------------------------- */

/** @test Threads acquiring and releasing at once never lose a buffer or share one, and none is
 * refused: each of four threads holds one buffer of four at the most, so one is always free and
 * an acquire that comes back empty gave up when another thread changed the map under it. */
TEST(BufferPool, ConcurrentAcquireReleaseKeepsEveryBuffer) {
  constexpr std::size_t POOL_SIZE = 4;
  constexpr std::size_t THREADS = 4;
  constexpr std::size_t CYCLES = 50000;

  BufferPool pool(POOL_SIZE, 64);
  std::atomic<bool> start{false};
  std::atomic<std::size_t> shared{0};
  std::atomic<std::size_t> refused{0};

  std::vector<std::thread> crew;
  crew.reserve(THREADS);
  for (std::size_t id = 0; id < THREADS; ++id) {
    crew.emplace_back([&pool, &start, &shared, &refused, id]() {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (std::size_t cycle = 0; cycle < CYCLES; ++cycle) {
        MessageBuffer* buf = pool.acquire(8);
        if (buf == nullptr) {
          refused.fetch_add(1U, std::memory_order_relaxed);
          continue;
        }
        // The owner's mark must survive until the owner releases the buffer.
        const std::uint32_t MARK = static_cast<std::uint32_t>((id << 24U) | (cycle & 0xFFFFFFU));
        buf->fullUid = MARK;
        std::memcpy(buf->data, &MARK, sizeof(MARK));
        std::uint32_t stored = 0;
        std::memcpy(&stored, buf->data, sizeof(stored));
        if (buf->fullUid != MARK || stored != MARK) {
          shared.fetch_add(1U, std::memory_order_relaxed);
        }
        pool.release(buf);
      }
    });
  }
  start.store(true, std::memory_order_release);
  for (std::thread& member : crew) {
    member.join();
  }

  EXPECT_EQ(shared.load(), 0U);
  EXPECT_EQ(refused.load(), 0U) << "an acquire was refused with a buffer free";
  EXPECT_EQ(pool.available(), POOL_SIZE);

  // Every buffer can be taken again, each once.
  std::vector<MessageBuffer*> taken;
  taken.reserve(POOL_SIZE);
  for (std::size_t i = 0; i < POOL_SIZE; ++i) {
    MessageBuffer* buf = pool.acquire(8);
    ASSERT_NE(buf, nullptr) << "buffer " << i << " of " << POOL_SIZE << " did not come back";
    for (const MessageBuffer* earlier : taken) {
      EXPECT_NE(buf, earlier);
    }
    taken.push_back(buf);
  }
  EXPECT_EQ(pool.acquire(8), nullptr);
  for (MessageBuffer* buf : taken) {
    pool.release(buf);
  }
}

/** @test Holders of one shared buffer releasing at once return it once, after the last. */
TEST(BufferPool, ConcurrentReleasesOfSharedBufferReturnItOnce) {
  constexpr std::uint32_t HOLDERS = 4;
  constexpr std::uint32_t ROUNDS = 2000;

  BufferPool pool(1, 64);
  std::atomic<MessageBuffer*> current{nullptr};
  std::atomic<std::uint32_t> round{0};
  std::atomic<std::uint32_t> released{0};
  std::atomic<std::uint32_t> wiped{0};
  std::atomic<bool> stop{false};

  std::vector<std::thread> crew;
  crew.reserve(HOLDERS);
  for (std::uint32_t id = 0; id < HOLDERS; ++id) {
    crew.emplace_back([&pool, &current, &round, &released, &wiped, &stop]() {
      std::uint32_t seen = 0;
      for (;;) {
        std::uint32_t now = round.load(std::memory_order_acquire);
        while (now == seen && !stop.load(std::memory_order_acquire)) {
          std::this_thread::yield();
          now = round.load(std::memory_order_acquire);
        }
        if (now == seen) {
          return;
        }
        seen = now;
        MessageBuffer* buf = current.load(std::memory_order_acquire);
        // The round's mark is this holder's to read until it gives its reference up.
        if (buf->fullUid != now) {
          wiped.fetch_add(1U, std::memory_order_relaxed);
        }
        pool.release(buf);
        released.fetch_add(1U, std::memory_order_release);
      }
    });
  }

  std::uint32_t lostInRound = 0;
  for (std::uint32_t r = 1; r <= ROUNDS; ++r) {
    MessageBuffer* buf = pool.acquire(8);
    if (buf == nullptr) {
      lostInRound = r;
      break;
    }
    buf->fullUid = r;
    buf->setRefCount(HOLDERS);
    current.store(buf, std::memory_order_release);
    round.store(r, std::memory_order_release);
    while (released.load(std::memory_order_acquire) != r * HOLDERS) {
      std::this_thread::yield();
    }
    if (pool.available() != 1U) {
      lostInRound = r;
      break;
    }
  }
  stop.store(true, std::memory_order_release);
  for (std::thread& member : crew) {
    member.join();
  }

  EXPECT_EQ(lostInRound, 0U)
      << "the shared buffer was not back in the pool after every holder released it";
  EXPECT_EQ(wiped.load(), 0U) << "a holder found the buffer cleared before giving its reference up";
}

/* ----------------------------- Leak Detection Tests ----------------------------- */

/** @test Pool handles exhaustion and recovery correctly. */
TEST(BufferPool, ExhaustionAndRecovery) {
  constexpr std::size_t POOL_SIZE = 16;
  BufferPool pool(POOL_SIZE, 1024);

  std::vector<MessageBuffer*> buffers;

  for (std::size_t i = 0; i < POOL_SIZE; ++i) {
    MessageBuffer* buf = pool.acquire(100);
    ASSERT_NE(buf, nullptr);
    buffers.push_back(buf);
  }

  EXPECT_EQ(pool.available(), 0);
  EXPECT_EQ(pool.acquired(), POOL_SIZE);

  MessageBuffer* exhausted = pool.acquire(100);
  EXPECT_EQ(exhausted, nullptr);

  for (std::size_t i = 0; i < buffers.size(); i += 2) {
    pool.release(buffers[i]);
  }

  EXPECT_EQ(pool.available(), POOL_SIZE / 2);
  EXPECT_EQ(pool.acquired(), POOL_SIZE / 2);

  MessageBuffer* reacquired = pool.acquire(100);
  EXPECT_NE(reacquired, nullptr);
  pool.release(reacquired);

  for (std::size_t i = 1; i < buffers.size(); i += 2) {
    pool.release(buffers[i]);
  }

  EXPECT_EQ(pool.available(), POOL_SIZE);
  EXPECT_EQ(pool.acquired(), 0);
}

/* ----------------------------- Edge Case Tests ----------------------------- */

/** @test Acquire with zero size returns buffer with minimum capacity. */
TEST(BufferPool, AcquireZeroSize) {
  BufferPool pool(16, 1024);

  MessageBuffer* buf = pool.acquire(0);

  EXPECT_NE(buf, nullptr);
  EXPECT_TRUE(buf->isValid());

  pool.release(buf);
}

/** @test Small pool (single buffer) works correctly. */
TEST(BufferPool, SingleBufferPool) {
  BufferPool pool(1, 512);

  EXPECT_EQ(pool.size(), 1);
  EXPECT_EQ(pool.available(), 1);

  MessageBuffer* buf = pool.acquire(100);
  ASSERT_NE(buf, nullptr);

  EXPECT_EQ(pool.available(), 0);

  MessageBuffer* exhausted = pool.acquire(100);
  EXPECT_EQ(exhausted, nullptr);

  pool.release(buf);

  EXPECT_EQ(pool.available(), 1);
}

/** @test Large pool (many buffers) allocates correctly. */
TEST(BufferPool, LargePool) {
  constexpr std::size_t LARGE_POOL_SIZE = 512;
  BufferPool pool(LARGE_POOL_SIZE, 1024);

  EXPECT_EQ(pool.size(), LARGE_POOL_SIZE);
  EXPECT_EQ(pool.available(), LARGE_POOL_SIZE);

  std::vector<MessageBuffer*> buffers;
  for (std::size_t i = 0; i < LARGE_POOL_SIZE; ++i) {
    MessageBuffer* buf = pool.acquire(100);
    ASSERT_NE(buf, nullptr);
    buffers.push_back(buf);
  }

  EXPECT_EQ(pool.available(), 0);

  for (MessageBuffer* buf : buffers) {
    pool.release(buf);
  }

  EXPECT_EQ(pool.available(), LARGE_POOL_SIZE);
}

/** @test A pool size that is not a multiple of the map word hands out each buffer once. */
TEST(BufferPool, SizeBetweenMapWordsHandsOutEachBufferOnce) {
  constexpr std::size_t POOL_SIZE = 70;
  BufferPool pool(POOL_SIZE, 32);

  EXPECT_EQ(pool.available(), POOL_SIZE);

  std::vector<MessageBuffer*> buffers;
  buffers.reserve(POOL_SIZE);
  for (std::size_t i = 0; i < POOL_SIZE; ++i) {
    MessageBuffer* buf = pool.acquire(32);
    ASSERT_NE(buf, nullptr);
    ASSERT_NE(buf->data, nullptr);
    for (const MessageBuffer* earlier : buffers) {
      ASSERT_NE(buf, earlier);
      ASSERT_NE(buf->data, earlier->data);
    }
    buffers.push_back(buf);
  }

  EXPECT_EQ(pool.acquire(32), nullptr);
  EXPECT_EQ(pool.available(), 0U);

  // Returned from the last word first.
  for (std::size_t i = POOL_SIZE; i > 0; --i) {
    pool.release(buffers[i - 1]);
    EXPECT_EQ(pool.available(), POOL_SIZE - i + 1);
  }
}

/* ----------------------------- Refcount Tests ----------------------------- */

/** @test addRef increments refcount. */
TEST(BufferPool, AddRefIncrementsRefcount) {
  BufferPool pool(16, 1024);

  MessageBuffer* buf = pool.acquire(100);
  ASSERT_NE(buf, nullptr);

  EXPECT_EQ(buf->getRefCount(), 1);

  buf->addRef();
  EXPECT_EQ(buf->getRefCount(), 2);

  buf->addRef();
  EXPECT_EQ(buf->getRefCount(), 3);

  // One release per reference returns the buffer.
  pool.release(buf);
  pool.release(buf);
  pool.release(buf);
  EXPECT_EQ(pool.available(), pool.size());
}

/** @test Multiple releases with refcount>1 only returns on last release. */
TEST(BufferPool, MultipleReleasesWithRefcount) {
  BufferPool pool(16, 1024);

  MessageBuffer* buf = pool.acquire(100);
  ASSERT_NE(buf, nullptr);
  EXPECT_EQ(pool.available(), 15);

  // Simulate multicast to 3 recipients
  buf->setRefCount(3);
  EXPECT_EQ(buf->getRefCount(), 3);

  // First release: refcount 3->2, buffer NOT returned
  pool.release(buf);
  EXPECT_EQ(pool.available(), 15); // Still 15

  // Second release: refcount 2->1, buffer NOT returned
  pool.release(buf);
  EXPECT_EQ(pool.available(), 15); // Still 15

  // Third release: refcount 1->0, buffer returned
  pool.release(buf);
  EXPECT_EQ(pool.available(), 16); // Now 16
}

/** @test clear() resets refcount to 1. */
TEST(BufferPool, ClearResetsRefcount) {
  BufferPool pool(16, 1024);

  MessageBuffer* buf = pool.acquire(100);
  ASSERT_NE(buf, nullptr);

  buf->setRefCount(10);
  EXPECT_EQ(buf->getRefCount(), 10);

  buf->clear();
  EXPECT_EQ(buf->getRefCount(), 1);

  pool.release(buf);
}

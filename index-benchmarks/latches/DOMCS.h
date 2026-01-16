#pragma once

#include <atomic>
#include <cstdint>
#include <immintrin.h>
#include <cassert>
#include "OMCSImpl.h"

namespace domcs {

// Defined with specific alignment requirements
#ifndef CACHELINE_SIZE
#define CACHELINE_SIZE 64
#endif

class DOMCSLock;

struct alignas(CACHELINE_SIZE * 2) DOMCSQNode {
    // TaskFunc receives: 1) Input Argument Ptr, 2) Output Response Buffer Ptr
    using TaskFunc = void (*)(void* arg_client, void* result, void* arg_server);

    // Group 1: Links and Task Data 
    struct alignas(CACHELINE_SIZE * 2) nextGroup {
        std::atomic<DOMCSQNode*> next = nullptr;
        std::atomic<TaskFunc> task_func = nullptr;
        char task_arg[CACHELINE_SIZE * 2 - sizeof(std::atomic<DOMCSQNode*>) - sizeof(std::atomic<TaskFunc>)] = {0};
    };
    nextGroup next_group;
    static_assert(sizeof(nextGroup) == CACHELINE_SIZE * 2);

    // Group 2: Status and Response Data
    struct alignas (CACHELINE_SIZE * 2) versionGroup {
        std::atomic<uint64_t> version {0};
#ifndef NDEBUG
        DOMCSLock *lock_;
#endif
        std::atomic<bool> delegated {false};
        std::atomic<bool> unreusable {false};
        std::atomic<bool> response_ready {false};
#ifndef NDEBUG
        alignas(8) char response[CACHELINE_SIZE * 2 - sizeof(std::atomic<uint64_t>) - sizeof(std::atomic<bool>) * 3 - sizeof(DOMCSLock*) - 5] = {0};
#else
        alignas(8) char response[CACHELINE_SIZE * 2 - sizeof(std::atomic<uint64_t>) - sizeof(std::atomic<bool>) * 3 - 5] = {0};
#endif
    };
    versionGroup version_group;
    static_assert(sizeof(versionGroup) == CACHELINE_SIZE * 2);
    // No explicit padding needed at the end as struct size will be padded to alignment (256)

#ifndef NDEBUG
    void set_omcs(DOMCSLock *lock) { version_group.lock_ = lock; }
    void assert_omcs(DOMCSLock *lock) { assert(version_group.lock_ == lock); }
#endif
    inline void set_next_group(DOMCSQNode *n, TaskFunc f, void* args, size_t arg_size) { 
        
        next_group.task_func.store(f, std::memory_order_relaxed);
        assert(arg_size <= sizeof(next_group.task_arg));
        if (arg_size > 0) {
            memcpy(next_group.task_arg, args, arg_size);
        }
        next_group.next.store(n, std::memory_order_release);
    }
    inline void set_next(DOMCSQNode *n) {
        next_group.next.store(n,  std::memory_order_release);
    }   
    inline DOMCSQNode *get_next() const { return next_group.next.load(std::memory_order_acquire); }
    inline TaskFunc get_task_func() const { return next_group.task_func.load(std::memory_order_acquire); }

    inline void set_unreusable(bool val) {
        version_group.unreusable.store(val, std::memory_order_release);
    }
    inline bool is_unreusable() const {
        return version_group.unreusable.load(std::memory_order_acquire);
    }
    inline bool is_delegated() const {
        return version_group.delegated.load(std::memory_order_acquire);
    }
    inline void set_delegated(bool val) {
        version_group.delegated.store(val, std::memory_order_release);
    }
    inline uint64_t get_version() const {
        return version_group.version.load(std::memory_order_acquire);
    }
    inline void set_version(uint64_t v) {
        version_group.version.store(v, std::memory_order_release);
    }
    inline void* get_task_arg() {
        return static_cast<void*>(next_group.task_arg);
    }
    
    // --- Response Buffer API ---
    // Returns pointer to response buffer where TaskFunc should write its result
    inline void* get_response_ptr() {
        return static_cast<void*>(version_group.response);
    }
    // Flags that the response has been written
    inline void set_response_ready(bool val) {
        version_group.response_ready.store(val, std::memory_order_release);
    }

    inline bool is_response_ready() const {
        return version_group.response_ready.load(std::memory_order_acquire);
    }

    inline void set_response(void* resp, size_t resp_size) {
        assert(resp_size <= sizeof(version_group.response));
        if (resp_size > 0) {
            memcpy(static_cast<void*>(version_group.response), resp, resp_size);
        }
        version_group.response_ready.store(true, std::memory_order_release);
    }
    inline void* get_response() const {
        if (!version_group.response_ready.load(std::memory_order_acquire)) {
            return nullptr;
        }
        return static_cast<void*>(const_cast<char*>(version_group.response));
    }
};

#ifdef OMCS_OFFSET
extern DOMCSQNode *base_qnode;
#endif

class DOMCSLock {
 public:
#ifdef OMCS_OFFSET
  static constexpr uint64_t kQueueNodeIdBits = 10;  // At most 1024 qnodes
  static constexpr uint64_t kNumQueueNodes = 1 << kQueueNodeIdBits;
  static constexpr uint64_t kVersionBits = 52;
  static_assert(kQueueNodeIdBits + kVersionBits + 2 <= 64);
#endif

  static constexpr uint64_t kLockedBit = 1ull << 63;
#ifdef OMCS_OP_READ
  static constexpr uint64_t kConsistentBit = 1ull << 62;
#endif
  static constexpr uint64_t kInvalidVersion = 0;
  static constexpr uint64_t kVersionStride = 1;
  static constexpr uint64_t kNextUnlockedVersion = kVersionStride - kLockedBit;

#ifdef OMCS_OFFSET
  static constexpr uint64_t kVersionMask = 0xfffffffffffff;
#ifdef OMCS_OP_READ
  static constexpr uint64_t kQNodeIdMask = ~(kVersionMask | kLockedBit | kConsistentBit);
#else
  static constexpr uint64_t kQNodeIdMask = ~(kVersionMask | kLockedBit);
#endif  // OMCS_OP_READ
#endif  // OMCS_OFFSET

  static constexpr int kMaxHTMRetries = 1024;

  template <typename T>
  static inline bool has_locked_bit(const T val) {
    return (reinterpret_cast<uint64_t>(val) & kLockedBit);
  }

  static inline bool is_version(const uint64_t ptr) { return !has_locked_bit(ptr); }

  static inline DOMCSQNode *get_qnode_ptr(uint64_t version) {
    assert(has_locked_bit(version));
#ifdef OMCS_OFFSET
    // [version] is a snapshot of the lock word
    return base_qnode + ((version & kQNodeIdMask) >> kVersionBits);
#else
#ifdef OMCS_OP_READ
    return reinterpret_cast<OMCSQNode *>(version & (~(kLockedBit | kConsistentBit)));
#else
    return reinterpret_cast<OMCSQNode *>(version & ~kLockedBit);
#endif  // OMCS_OP_READ
#endif  // OMCS_OFFSET
  }

  static inline uint64_t make_qnode_ptr(DOMCSQNode *const ptr) {
    assert(!has_locked_bit(ptr));
#ifdef OMCS_OFFSET
    return (static_cast<uint64_t>(ptr - base_qnode) << kVersionBits) | kLockedBit;
#else
    return reinterpret_cast<uint64_t>(ptr) | kLockedBit;
#endif
  }

  static inline uint64_t make_locked_version(const uint64_t v) {
    assert(!has_locked_bit(v));
    return v | kLockedBit;
  }

 private:
  std::atomic<uint64_t> tail_{0};

 public:
  DOMCSLock() = default;

  DOMCSLock(const DOMCSLock &) = delete;
  DOMCSLock &operator=(const DOMCSLock &) = delete;

  uint64_t lock() {
    int cas_failure = 0;
    while (true) {
      bool restart = false;
      uint64_t version = try_begin_read(restart);
      if (restart) {
        continue;
      }

      uint64_t curr = version;
      uint64_t locked = DOMCSLock::make_locked_version(version);
      if (!tail_.compare_exchange_strong(curr, locked)) {
        // XXX(shiges): This seem to hinder performance; maybe tune params?
        // cas_failure++;
        continue;
      }
      // lock acquired
      return version;
    }
  }

  bool try_lock(uint64_t version) {
    if (!validate_read(version)) {
      return false;
    }

    uint64_t curr = version;
    uint64_t locked = DOMCSLock::make_locked_version(version);
    return tail_.compare_exchange_strong(curr, locked);
  }

  void unlock() {
    assert(DOMCSLock::has_locked_bit(tail_.load()));
#if defined(NO_FAA)
    uint64_t v = tail_.load(std::memory_order_acquire);
    tail_.store(v + kNextUnlockedVersion, std::memory_order_release);
#else
    tail_.fetch_add(kNextUnlockedVersion);
#endif
  }

  void unlock(uint64_t v) {
#if defined(ST_ONLY)
    assert(!(DOMCSLock::has_locked_bit(v)));
    tail_.store(v + kVersionStride, std::memory_order_release);
#else
    (void)v;
    unlock();
#endif
  }

  inline bool lock_begin(DOMCSQNode *qnode) {
    assert(qnode != nullptr);

#ifndef NDEBUG
    qnode->set_omcs(this);
#endif

    qnode->set_next(nullptr);
    qnode->set_version(DOMCSLock::kInvalidVersion);
    uint64_t self = DOMCSLock::make_qnode_ptr(qnode);
    uint64_t version = tail_.exchange(self);

    if (DOMCSLock::is_version(version)) {
#ifdef OMCS_OFFSET
      assert((version & kQNodeIdMask) == 0);
      // Doesn't matter if opread is enabled, we need to apply the mask
      uint64_t v0 = version & kVersionMask;
#else
#ifdef OMCS_OP_READ
      uint64_t v0 = version & ~kConsistentBit;
#else
      uint64_t v0 = version;
#endif  // OMCS_OP_READ
#endif  // OMCS_OFFSET
      uint64_t v1 = v0 + kVersionStride;
      qnode->set_version(v1);
      return false;
    }

    DOMCSQNode *pred = DOMCSLock::get_qnode_ptr(version);
    pred->set_next(qnode);

    while (qnode->get_version() == DOMCSLock::kInvalidVersion) {
    }
    return true;
  }

  inline bool lock_begin_or_delegate(DOMCSQNode *qnode, typename DOMCSQNode::TaskFunc task_func,
                                    void* task_arg, size_t arg_size, bool &acquired) {
    assert(qnode != nullptr);
#ifndef NDEBUG
    qnode->set_omcs(this);
#endif
    
    uint64_t self = DOMCSLock::make_qnode_ptr(qnode);
    uint64_t version = tail_.exchange(self);

    if (DOMCSLock::is_version(version)) {
#ifdef OMCS_OFFSET
      assert((version & kQNodeIdMask) == 0);
      // Doesn't matter if opread is enabled, we need to apply the mask
      uint64_t v0 = version & kVersionMask;
#else
#ifdef OMCS_OP_READ
      uint64_t v0 = version & ~kConsistentBit;
#else
      uint64_t v0 = version;
#endif  // OMCS_OP_READ
#endif  // OMCS_OFFSET
      uint64_t v1 = v0 + kVersionStride;
      qnode->set_version(v1);
      acquired = true;
      return false;
    }

    DOMCSQNode *pred = DOMCSLock::get_qnode_ptr(version);
    
    qnode->set_unreusable(true);
    qnode->set_response_ready(false);
    qnode->set_delegated(false);

    pred->set_next_group(qnode, task_func, task_arg, arg_size);

    while (true) {
        if (qnode->is_delegated()) {
            acquired = false;
            return true;
        }
        if (qnode->get_version() != DOMCSLock::kInvalidVersion) {
            acquired = true;
            return true;
        }
    }
  }

  inline void lock_turn_off_opread() {
#ifdef OMCS_OP_READ
#ifdef OMCS_OFFSET
    // Remove the consistent bit + version (actually not necessary to remove version, but just to be clear)
    tail_.fetch_and(~(kConsistentBit | kVersionMask));
#else
    tail_.fetch_and(~kConsistentBit);
#endif
#endif
  }

  inline void lock(DOMCSQNode *qnode) { lock(qnode, nullptr); }

  template <class Callback>
  inline void lock(DOMCSQNode *qnode, Callback &&cb) {
    assert(qnode != nullptr);

#ifndef NDEBUG
    qnode->set_omcs(this);
#endif

    qnode->set_next(nullptr);
    qnode->set_version(DOMCSLock::kInvalidVersion);
    uint64_t self = DOMCSLock::make_qnode_ptr(qnode);
    uint64_t version = tail_.exchange(self);

    if (DOMCSLock::is_version(version)) {
#ifdef OMCS_OFFSET
      assert((version & kQNodeIdMask) == 0);
      // Doesn't matter if opread is enabled, we need to apply the mask
      uint64_t v0 = version & kVersionMask;
#else
#ifdef OMCS_OP_READ
      uint64_t v0 = version & ~kConsistentBit;
#else
      uint64_t v0 = version;
#endif  // OMCS_OP_READ
#endif  // OMCS_OFFSET
      uint64_t v1 = v0 + kVersionStride;
      qnode->set_version(v1);

      if constexpr (std::is_invocable_v<Callback>) {
        cb();
      }
      return;
    }

    DOMCSQNode *pred = DOMCSLock::get_qnode_ptr(version);
    pred->set_next(qnode);

    while (qnode->get_version() == DOMCSLock::kInvalidVersion) {
    }

#if !defined(OMCS_OP_READ_NEW_API_CALLBACK_BASELINE)
    if constexpr (std::is_invocable_v<Callback>) {
      cb();
    }
#endif
#ifdef OMCS_OP_READ
#ifdef OMCS_OFFSET
    // Remove the consistent bit + version (actually not necessary to remove version, but just to be clear)
    tail_.fetch_and(~(kConsistentBit | kVersionMask));
#else
    tail_.fetch_and(~kConsistentBit);
#endif
#endif
#if defined(OMCS_OP_READ_NEW_API_CALLBACK_BASELINE)
    if constexpr (std::is_invocable_v<Callback>) {
      cb();
    }
#endif
  }

  inline bool try_lock(DOMCSQNode *qnode, uint64_t version) {
    if (!validate_read(version)) {
      return false;
    }

    assert(qnode != nullptr);

#ifndef NDEBUG
    qnode->set_omcs(this);
#endif

    uint64_t v0 = version;
    uint64_t v1 = v0 + kVersionStride;

    qnode->set_next(nullptr);
    qnode->set_version(v1);

    uint64_t curr = version;
    uint64_t self = DOMCSLock::make_qnode_ptr(qnode);

    return tail_.compare_exchange_strong(curr, self);
  }

  void unlock(DOMCSQNode *qnode) {
    assert(qnode != nullptr);

#ifndef NDEBUG
    qnode->assert_omcs(this);
#endif

    DOMCSQNode *succ = qnode->get_next();
    if (succ == nullptr) {
      uint64_t v0 = qnode->get_version();
      assert(!DOMCSLock::has_locked_bit(v0));
      uint64_t self = DOMCSLock::make_qnode_ptr(qnode);
      if (tail_.compare_exchange_strong(self, v0)) {
        qnode->set_unreusable(false);
        return;
      }

#ifdef OMCS_OP_READ
#ifdef OMCS_OFFSET
      // Add a special "allow to read" bit together with my (new) version
      // number to give the readers a chance
      tail_.fetch_or(kConsistentBit | qnode->get_version());
#else
      // Add a special "allow to read" bit to give the readers a chance
      tail_.fetch_or(kConsistentBit);
#endif  // OMCS_OFFSET
#endif  // OMCS_OP_READ

      do {
        succ = qnode->get_next();
      } while (succ == nullptr);
    } else {
#ifdef OMCS_OP_READ
      // Add a special "allow to read" bit to give the readers a chance
#ifdef OMCS_OFFSET
      tail_.fetch_or(kConsistentBit | qnode->get_version());
#else
      tail_.fetch_or(kConsistentBit);
#endif
#endif
    }

    assert(succ != nullptr);
    uint64_t v0 = qnode->get_version();
    uint64_t v1 = v0 + kVersionStride;
    assert(v1 != DOMCSLock::kInvalidVersion);
    succ->set_version(v1);
    qnode->set_unreusable(false);
  }

  DOMCSQNode* do_task_and_move_next(DOMCSQNode *qnode, bool &success, void* server_arg) {
    assert(qnode != nullptr);
    success = false;
    DOMCSQNode* next = qnode->get_next();
    if(next == nullptr) {
        return nullptr;
    }
    next->set_delegated(true);
    auto task_func = qnode->get_task_func();
    if (task_func != nullptr) {
        // Execute Task: (ArgPtr, ResultPtr)
        // TaskFunc is responsible for casting and writing result to ResultPtr.
        task_func(qnode->get_task_arg(), next->get_response_ptr(), server_arg);
        
        next->set_response_ready(true);
        success = true;
        qnode->set_unreusable(false);
        return next;
    }
    return next;
  }

  uint64_t begin_read() const {
    while (true) {
      bool restart = false;
      uint64_t version = try_begin_read(restart);
      if (!restart) {
        return version;
      }
    }
  }

  uint64_t try_begin_read(bool &restart) const {
    uint64_t version = tail_.load(std::memory_order_acquire);
#ifdef OMCS_OP_READ
    restart = DOMCSLock::has_locked_bit(version) && !(version & kConsistentBit);
#else
    restart = DOMCSLock::has_locked_bit(version);
#endif
    // If [restart] hasn't been changed to false, [version]
    // is guaranteed to be a version.
    return version;
  }

  bool validate_read(uint64_t version) const {
#ifndef OMCS_OP_READ
    assert(!DOMCSLock::has_locked_bit(version));
#endif
    uint64_t v = tail_.load(std::memory_order_acquire);
    return version == v;
  }

  bool is_locked() const {
    uint64_t version = tail_.load(std::memory_order_acquire);
    return DOMCSLock::has_locked_bit(version);
  }
};

}  // namespace domcs



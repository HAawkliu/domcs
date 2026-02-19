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

// Maximum size for task argument buffer 64 bytes
#ifndef MAX_TASK_ARG_SIZE
#define MAX_TASK_ARG_SIZE 104
#endif

// Maximum size for response buffer 128 bytes
#ifndef MAX_RESPONSE_SIZE
#define MAX_RESPONSE_SIZE 120
#endif

#ifndef MAX_DELEGATED_TASKS
#define MAX_DELEGATED_TASKS 32
#endif

class DOMCSLock;

struct alignas(CACHELINE_SIZE * 2) DOMCSQNode {
    
    using TaskFunc = void (*)(void* arg_client, void* result, bool &stop);
    static constexpr uint64_t used = 1ull << 63;
    static constexpr uint64_t delegated = 1ull << 62;
    static constexpr uint64_t version_mask = ~(used | delegated);
    static constexpr uint64_t status_mask = used | delegated;
    
    // Group 1: Links 
    struct alignas (CACHELINE_SIZE * 2) linkGroup {
        std::atomic<DOMCSQNode*> next = nullptr; // Version number for this node (8 bytes) 
        alignas(8) char response[MAX_RESPONSE_SIZE] = {0}; // Response buffer (120 bytes)
    };

    linkGroup link_group;
    static_assert(sizeof(linkGroup) == CACHELINE_SIZE * 2);

    // Group 2: Status and Response Data
    struct alignas (CACHELINE_SIZE * 2) versionGroup {
        std::atomic<uint64_t> version {0}; // 8 bytes
        alignas(8) TaskFunc task_func {nullptr}; // 8 bytes
        alignas(8) char task_arg[MAX_TASK_ARG_SIZE] = {0}; // Task argument buffer (112 bytes)

    };
    versionGroup version_group;
    static_assert(sizeof(versionGroup) == CACHELINE_SIZE * 2);
    // No explicit padding needed at the end as struct size will be padded to alignment (256)

    inline void set_task(DOMCSQNode *n, TaskFunc f, void* args, size_t arg_size) { 
        
        version_group.task_func = f;
        assert(arg_size <= sizeof(version_group.task_arg));
        if (arg_size > 0) {
            memcpy(version_group.task_arg, args, arg_size);
        }
    }
    inline void set_next(DOMCSQNode *n) {
        link_group.next.store(n,  std::memory_order_release);
    }   
    inline DOMCSQNode *get_next() const { return link_group.next.load(std::memory_order_acquire); }
    inline TaskFunc get_task_func() const { return version_group.task_func; }

    
    inline void set_delegated(uint64_t v) {
        uint64_t v0 = version_group.version.load(std::memory_order_acquire);
        uint64_t v1 = (v0 & DOMCSQNode::used) | DOMCSQNode::delegated | (v & DOMCSQNode::version_mask);
        version_group.version.store(v1, std::memory_order_release);
    }
    inline uint64_t get_version() const {
        return version_group.version.load(std::memory_order_acquire);
    }
    inline void set_version(uint64_t v) {
        uint64_t v0 = version_group.version.load(std::memory_order_acquire);
        uint64_t v1 = (v0 & DOMCSQNode::status_mask) | (v & DOMCSQNode::version_mask);
        version_group.version.store(v1, std::memory_order_release);
    }
    inline void* get_task_arg() {
        return static_cast<void*>(version_group.task_arg);
    }
    
    inline bool is_used() const {
        return (version_group.version.load(std::memory_order_acquire) & DOMCSQNode::used) != 0;
    }

    inline void set_used() {
        uint64_t v = version_group.version.load(std::memory_order_acquire);
        version_group.version.store(v | DOMCSQNode::used, std::memory_order_release);
    }

    inline void clear_used() {
        uint64_t v = version_group.version.load(std::memory_order_acquire);
        version_group.version.store(v & ~DOMCSQNode::used, std::memory_order_release);
    }

    inline void clear_and_set_used(){
        version_group.version.store(DOMCSQNode::used, std::memory_order_release);
    }

    // --- Response Buffer API ---
    // Returns pointer to response buffer where TaskFunc should write its result
    inline void* get_response_ptr() {
        return static_cast<void*>(link_group.response);
    }
    inline void set_response(void* resp, size_t resp_size) {
        assert(resp_size <= sizeof(link_group.response));
        if (resp_size > 0) {
            memcpy(static_cast<void*>(link_group.response), resp, resp_size);
        }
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

    qnode->set_task(qnode, task_func, task_arg, arg_size);
    qnode->set_next(nullptr);
    qnode->clear_and_set_used();

    // LOG(INFO) << "lock_begin_or_delegate: qnode=" << qnode << " this=" << this << std::endl;
    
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
      // LOG(INFO) << "lock_begin_or_delegate: lock acquired, qnode=" << qnode << " this=" << this << std::endl;
      return false;
    }

    DOMCSQNode *pred = DOMCSLock::get_qnode_ptr(version);
    pred->set_next(qnode);

    while (true) {
        uint64_t v = qnode->get_version();
        if ((v & DOMCSQNode::version_mask) != DOMCSLock::kInvalidVersion) {
            if(v & DOMCSQNode::delegated) {
                acquired = false;
                // LOG(INFO) << "lock_begin_or_delegate: delegated, qnode=" << qnode << " this=" << this << std::endl;
                return true;
            } else {
                acquired = true;
                // LOG(INFO) << "lock_begin_or_delegate: lock acquired after wait, qnode=" << qnode << " this=" << this << std::endl;
                return true;
            }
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

    DOMCSQNode *succ = qnode->get_next();
    if (succ == nullptr) {
      uint64_t v0 = qnode->get_version() & kVersionMask;
      assert(!DOMCSLock::has_locked_bit(v0));
      uint64_t self = DOMCSLock::make_qnode_ptr(qnode);
      if (tail_.compare_exchange_strong(self, v0)) {
        qnode->clear_used();
        // LOG(INFO) << "unlock: no successor, released lock, qnode=" << qnode << " this=" << this << " version=" << v0 << std::endl;
        return;
      }

#ifdef OMCS_OP_READ
#ifdef OMCS_OFFSET
      // Add a special "allow to read" bit together with my (new) version
      // number to give the readers a chance
      tail_.fetch_or(kConsistentBit | (qnode->get_version() & kVersionMask));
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
      tail_.fetch_or(kConsistentBit | (qnode->get_version() & kVersionMask));
#else
      tail_.fetch_or(kConsistentBit);
#endif
#endif
    }

    assert(succ != nullptr);
    uint64_t v0 = qnode->get_version() & kVersionMask;
    uint64_t v1 = v0 + kVersionStride;
    assert(v1 != DOMCSLock::kInvalidVersion);
    succ->set_version(v1);
    qnode->clear_used();
    // LOG(INFO) << "unlock: delegated to successor, qnode=" << qnode << " this=" << this << " version=" << v1 << " succ=" << succ << std::endl;
  }

  void unlock_and_delegate(DOMCSQNode *qnode) {
    assert(qnode != nullptr);
    DOMCSQNode *succ = qnode->get_next();
    if (succ == nullptr) {
      unlock(qnode);
      return;
    }

    bool stop = false;
    int cnt = 0;
    

    while (!stop && cnt < MAX_DELEGATED_TASKS) {
      cnt++;
      if(succ == nullptr) { // no more successor, just release
          break;
      }
      auto task_func = succ->get_task_func();
      if (task_func != nullptr) {
        uint64_t v0 = qnode->get_version() & kVersionMask;
        uint64_t v1 = v0 + kVersionStride;
        DOMCSQNode *tmp = qnode;
        qnode = succ;
        tmp->clear_used();
        // TaskFunc is responsible for casting and writing result to ResultPtr.
        task_func(qnode->get_task_arg(), qnode->get_response_ptr(), stop);
        qnode->set_delegated(v1);
        // LOG(INFO) << "unlock_and_delegate: delegated task executed, qnode=" << qnode << " this=" << this << " version=" << v1 << std::endl;


        if(cnt % 4 == 0) {
#ifdef OMCS_OP_READ
      // Add a special "allow to read" bit to give the readers a chance
#ifdef OMCS_OFFSET
      tail_.fetch_or(kConsistentBit | v1, std::memory_order_release);
#else
      tail_.fetch_or(kConsistentBit);
#endif
#endif
        }

        succ = qnode->get_next();
      } else { // no task func, pass to successor
        break;
      }
    }
    lock_turn_off_opread();
    unlock(qnode);
    }

  // DOMCSQNode* do_task_and_move_next(DOMCSQNode *qnode, bool &success, void* server_arg) {
  //   assert(qnode != nullptr);
  //   success = false;
  //   DOMCSQNode* next = qnode->get_next();
  //   if(next == nullptr) {
  //       return qnode;
  //   }
  //   next->set_delegated();
  //   auto task_func = next->get_task_func();
  //   if (task_func != nullptr) {
  //       // TaskFunc is responsible for casting and writing result to ResultPtr.
  //       task_func(next->get_task_arg(), next->get_response_ptr(), server_arg);
        
  //       next->set_response_ready();
  //       success = true;
  //       qnode->set_available();
  //       return next;
  //   }
  //   return qnode;
  // }

  uint64_t begin_read() const {
    while (true) {
      bool restart = false;
      uint64_t version = try_begin_read(restart);
      if (!restart) {
        return version;
      }
    }
  }

  // DOMCSQNode* collect_and_move_next(DOMCSQNode *qnode, bool &success, void* server_arg) {
  //   assert(qnode != nullptr);
  //   success = false;
  //   DOMCSQNode* next = qnode->get_next();
  //   if(next == nullptr) {
  //       return qnode;
  //   }
  //   next->set_delegated();
  //   auto task_func = next->get_task_func();
  //   if (task_func != nullptr) {
  //       // TaskFunc is responsible for casting and writing result to ResultPtr.
  //       // In this case, TaskFunc is collect function
  //       task_func(next->get_task_arg(), next->get_response_ptr(), server_arg);
        
  //       // next->set_response_ready();
  //       // do not response immidiately
  //       success = true;
  //       // qnode->set_available();
  //       // do not set available immidiately
  //       return next;
  //   }
  //   return qnode;
  // }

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



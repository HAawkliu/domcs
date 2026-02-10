#pragma once

#if defined(BTREE_SYNC_IMPL)
#error "BTree synchronization implementation is defined multiple times."
#endif
#define BTREE_SYNC_IMPL

#include "BTreeCommon.h"
#include "latches/DOMCS.h"
#include "latches/OMCSOffset.h"
#include <new>
#include <unordered_map>

// Define macros for DOMCS Context
#if defined(OMCS_OFFSET)
#define DEFINE_CONTEXT(q) domcs::DOMCSQNode &q = *offset::get_available_qnode()
#else
#define DEFINE_CONTEXT(q) domcs::DOMCSQNode q
#endif

#ifndef MAX_DELEGATED_TASKS
#define MAX_DELEGATED_TASKS 32
#endif

#include <fstream>
#include <mutex>

namespace btreeolc {


template <class Key, class Value>
struct BTreeDOMCSLeaf : public BTreeBase<Key, Value> {
  using BTreeBase<Key, Value>::root;
  using BTreeBase<Key, Value>::yield;
  using BTreeBase<Key, Value>::makeRoot;
  using BTreeBase<Key, Value>::lookup;
  using BTreeBase<Key, Value>::scan;

  BTreeDOMCSLeaf() {
      std::cout << "BTree with DOMCS on leaf nodes." << std::endl;
      std::cout << "Page size (bytes): " << pageSize << std::endl;
      root = new BTreeLeaf<Key, Value>();
  }

  // --- Helpers for Tasks ---

  enum class TaskType {
      Insert,
      Update,
      Remove
  };



  struct Args{
      TaskType task_type;
      Key k;
      Value v;
      BTreeLeaf<Key, Value>* leaf;
  }; 
  
  static_assert (sizeof(Args) <= 64, "Args size exceeds MAX_TASK_ARG_SIZE");


  
  
  static void doTask(void* arg, void* result_buffer, bool &stop) {
      Args* args = static_cast<Args*>(arg);
      if(args->task_type == TaskType::Insert) {
      if (args->leaf->isFull()) {
           // Optionally write status to result_buffer
           if (result_buffer) *static_cast<bool*>(result_buffer) = false; 
           stop = true;
           return; 
      }
#ifdef OMCS_OP_READ
      bool result = args->leaf->insert(args->k, args->v, true);
#else
      bool result = args->leaf->insert(args->k, args->v);
#endif
      if (result_buffer) *static_cast<bool*>(result_buffer) = result;
      } else if(args->task_type == TaskType::Update) {
#ifdef OMCS_OP_READ
      bool result = args->leaf->update(args->k, args->v, true);
#else
      bool result = args->leaf->update(args->k, args->v);
#endif
      if (result_buffer) *static_cast<bool*>(result_buffer) = result;
      } else if(args->task_type == TaskType::Remove) {
          // Currently no remove implementation
          if (result_buffer) *static_cast<bool*>(result_buffer) = false; 

      } else {
          // Unknown task
          if (result_buffer) *static_cast<bool*>(result_buffer) = false; 
      }
  }
  




  struct UnsafeNodeStack {
    // When used in optimistic bottom-up insertion, the stack holds references
    // to nodes that are not exclusively latched, and upgrades them after
    // reaching the leaf node.
    // When used in pessimistic top-down insertion, the stack holds references
    // to exclusively latched nodes.
   private:
    std::pair<NodeBase *, uint64_t> nodes[kMaxLevels];
    size_t top = 0;

   public:
    void Push(NodeBase *node, uint64_t version) {
      assert(top < kMaxLevels);
      nodes[top++] = {node, version};
    }
    std::pair<NodeBase *, uint64_t> Pop() {
      assert(top > 0);
      return nodes[--top];
    }
    std::pair<NodeBase *, uint64_t> Top() const {
      assert(top > 0);
      return nodes[top - 1];
    }
    size_t Size() const { return top; }
    void UpgradeAll(bool &needRestart) const {
      // Upgrade latches bottom-up. Upon any validation failure,
      // exclusively-latched nodes are released top-down.
      for (size_t i = top; i; i--) {
        auto [n, version] = nodes[i - 1];
        n->upgradeToWriteLockOrRestart(version, needRestart);
        if (needRestart) {
          for (size_t j = i; j < top; j++) {
            nodes[j].first->writeUnlock(nodes[j].second);
          }
          return;
        }
      }
    }
  };
  // --- Main Operations ---
  template <typename TaskFunc>
  bool doWorkOptimistically(Key k, TaskFunc task_func, Args* task_arg) {
    int restartCount = 0;
    bool opread = false;
  restart:
    if (restartCount++) yield(restartCount);
    bool needRestart = false;

    DEFINE_CONTEXT(q_);
    domcs::DOMCSQNode* q = &q_;

    UnsafeNodeStack read_nodes;
    uint64_t versionNode = OMCSLock::kInvalidVersion;
    uint64_t versionLeaf = OMCSLock::kInvalidVersion;
    NodeBase *node = root;
    if (node->getType() == PageType::BTreeInner) {
      versionNode = node->readLockOrRestart(needRestart);
      if (needRestart) goto restart;
    } else {
      bool acquired = false;
      task_arg->leaf = static_cast<BTreeLeaf<Key, Value> *>(node);
      opread = node->writeLockOrBeginOrDelegate(q, task_func, task_arg, sizeof(*task_arg), acquired);
      if(!acquired) {
        while(!q->is_response_ready()) {
            _mm_pause();
        }
        bool success = *static_cast<bool*>(q->get_response_ptr());
        if(success) {
            return true; 
        } else {
            goto restart; 
        }
      }
    }
    read_nodes.Push(node, versionNode);
    if (node != root) {
      if (node->getType() == PageType::BTreeLeaf) {
#ifdef OMCS_OP_READ
            if(opread) {
                node->writeLockTurnOffOpRead();
            }   
#endif
        node->writeUnlock(q);
      }
      goto restart;
    }

    while (node->getType() == PageType::BTreeInner) {
      auto inner = static_cast<BTreeInner<Key> *>(node);

      NodeBase *next = inner->children[inner->lowerBound(k)];
      node->checkOrRestart(versionNode, needRestart);
      if (needRestart) goto restart;

      // if [next] is not full, drop all remembered versions
      // on its ancestors
      bool release_ancestors = false;
      uint64_t versionNext = OMCSLock::kInvalidVersion;
      if (next->getType() == PageType::BTreeInner) {
        // [next] is an inner node
        versionNext = next->readLockOrRestart(needRestart);
        if (needRestart) goto restart;
        auto next_inner = static_cast<BTreeInner<Key> *>(next);
        if (!next_inner->isFull()) {
          release_ancestors = true;
        }
      } else {
        // [next] is a leaf node
        bool acquired = false;
        task_arg->leaf = static_cast<BTreeLeaf<Key, Value> *>(next);
        opread = next->writeLockOrBeginOrDelegate(q, task_func, task_arg, sizeof(*task_arg), acquired);
        if(!acquired) {
        while(!q->is_response_ready()) {
            _mm_pause();
        }
        bool success = *static_cast<bool*>(q->get_response_ptr());
        if(success) {
            return true; 
        } else {
            goto restart; 
        }
        }
        auto next_leaf = static_cast<BTreeLeaf<Key, Value> *>(next);
        if (!next_leaf->isFull()) {
          release_ancestors = true;
        }
      }
      node->readUnlockOrRestart(versionNode, needRestart);
      if (needRestart) {
        if (next->getType() == PageType::BTreeLeaf) {
#ifdef OMCS_OP_READ
            if(opread) {
                next->writeLockTurnOffOpRead();
            }
#endif   
            next->writeUnlock(q);
        }        
        goto restart;
      }

      if (release_ancestors) {
        while (read_nodes.Size() > 0) {
          read_nodes.Pop();
        }
      }
      read_nodes.Push(next, versionNext);

      node = next;
      versionNode = versionNext;
    }

    auto leaf = static_cast<BTreeLeaf<Key, Value> *>(node);
    if (leaf->isFull()) {
      // handle splits
      assert(leaf == read_nodes.Top().first);
      read_nodes.Pop();
      read_nodes.UpgradeAll(needRestart);
      if (needRestart) {
#ifdef OMCS_OP_READ
            if(opread) {
                node->writeLockTurnOffOpRead();
            }
#endif
        node->writeUnlock(q);
        goto restart;
      }
      Key sep;
      NodeBase *newNode = leaf->split(sep);
      if (read_nodes.Size() == 0) {
        // [leaf] has to be root
        assert(root == leaf);
        makeRoot(sep, leaf, newNode);
        node->writeUnlock(q);
      } else {
#ifdef OMCS_OP_READ
            if(opread) {
                node->writeLockTurnOffOpRead();
            }
#endif
        // [leaf] has a parent
        node->writeUnlock(q);
        while (read_nodes.Size() > 1) {
          auto [n, version] = read_nodes.Pop();
          assert(n->getType() == PageType::BTreeInner);
          auto parent = static_cast<BTreeInner<Key> *>(n);
          parent->insert(sep, newNode);
          newNode = parent->split(sep);
          n->writeUnlock(version);
        }
        assert(read_nodes.Size() == 1);
        auto [n, version] = read_nodes.Pop();
        assert(n->getType() == PageType::BTreeInner);
        auto parent = static_cast<BTreeInner<Key> *>(n);
        if (parent->isFull()) {
          assert(root == n);
          parent->insert(sep, newNode);
          newNode = parent->split(sep);
          makeRoot(sep, parent, newNode);
        } else {
          // We have finally found some space
          parent->insert(sep, newNode);
        }
        n->writeUnlock(version);
      }
      goto restart;
    } else {
      // no need to split, just insert into [leaf]
      assert(read_nodes.Size() == 1);
      switch (task_arg->task_type) {
        case TaskType::Insert:
#ifdef OMCS_OP_READ
          leaf->insert(static_cast<Args*>(task_arg)->k, static_cast<Args*>(task_arg)->v, opread);
#else
          leaf->insert(static_cast<Args*>(task_arg)->k, static_cast<Args*>(task_arg)->v);
#endif
          break;
        case TaskType::Update:
#ifdef OMCS_OP_READ
          leaf->update(static_cast<Args*>(task_arg)->k, static_cast<Args*>(task_arg)->v, opread);
#else
          leaf->update(static_cast<Args*>(task_arg)->k, static_cast<Args*>(task_arg)->v);
#endif
          break;
        case TaskType::Remove:
          // Currently no remove implementation
          break;
      }
      node->writeUnlockAndDelegate(q);
      return true;
    }
  } // End doWorkOptimistically

  bool insert(Key k, Value v) {
      Args args;
      args.task_type = TaskType::Insert;
      args.k = k;
      args.v = v;
      return doWorkOptimistically(k, doTask, &args);
  }

  bool remove(Key k) {
      Args args;
      args.task_type = TaskType::Remove;
      args.k = k;
      return doWorkOptimistically(k, doTask, &args);
  }

  bool update(Key k, Value v) {
      Args args;
      args.task_type = TaskType::Update;
      args.k = k;
      args.v = v;
      return doWorkOptimistically(k, doTask, &args);
  }
};

}

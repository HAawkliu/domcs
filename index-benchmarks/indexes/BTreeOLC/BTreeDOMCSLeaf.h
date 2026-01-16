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
#define MAX_DELEGATED_TASKS 8
#endif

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
#ifdef BTREE_DOMCS_RETURN_AFTER_RESPONSE
      std::cout << "Using BTREE_DOMCS_RETURN_AFTER_RESPONSE." << std::endl;
#endif
#ifdef BTREE_DOMCS_COLLECT_AND_BATCH
      std::cout << "Using BTREE_DOMCS_COLLECT_AND_BATCH." << std::endl;
#endif
      root = new BTreeLeaf<Key, Value>();
  }

  // --- Helpers for Tasks ---

  enum class TaskType {
      Insert,
      Update,
      Remove
  };

#ifdef BTREE_DOMCS_COLLECT_AND_BATCH
  struct ServerArgs{
    std::unordered_map<Key, std::pair<TaskType, Value>> data_map;
    int insert_cnt = 0;
  };
#else
  struct ServerArgs{
      BTreeLeaf<Key, Value>* leaf;
  };
#endif


  struct ClientArgs{
      Key k;
  };

  struct InsertTaskArgs : public ClientArgs {
      Value v;
  };


  
  
  static void insertTask(void* arg, void* result_buffer, void* server_arg) {
      InsertTaskArgs* args = static_cast<InsertTaskArgs*>(arg);
      ServerArgs* sargs = static_cast<ServerArgs*>(server_arg);
#ifdef BTREE_DOMCS_COLLECT_AND_BATCH
      auto it = sargs->data_map.find(args->k);
      if(it == sargs->data_map.end() || it->second.first != TaskType::Insert) {
          sargs->insert_cnt++;
      }
      sargs->data_map[args->k] = std::make_pair(TaskType::Insert, args->v);
      *static_cast<uint64_t*>(result_buffer) = 1; // Always return success for now
#else
      if (sargs->leaf->isFull()) {
           // Optionally write status to result_buffer
           if (result_buffer) *static_cast<uint64_t*>(result_buffer) = 0; 
           return; 
      }
      bool result = sargs->leaf->insert(args->k, args->v);
      if (result_buffer) *static_cast<uint64_t*>(result_buffer) = result ? 1 : 0;
#endif
  }
  
  struct updateTaskArgs : public ClientArgs {
      Value v;
  };

  static void updateTask(void* arg, void* result_buffer, void* server_arg) {
        updateTaskArgs* args = static_cast<updateTaskArgs*>(arg);
        ServerArgs* sargs = static_cast<ServerArgs*>(server_arg);
#ifdef BTREE_DOMCS_COLLECT_AND_BATCH
        sargs->data_map[args->k] = std::make_pair(TaskType::Update, args->v);
        if (result_buffer) *static_cast<uint64_t*>(result_buffer) = 1; // Always return success for now
#else
        bool result = sargs->leaf->update(args->k, args->v);
        if (result_buffer) *static_cast<uint64_t*>(result_buffer) = result ? 1 : 0;
#endif
  }

  struct removeTaskArgs : public ClientArgs {
  };

  static void removeTask(void* arg, void* result_buffer, void* server_arg) {
        removeTaskArgs* args = static_cast<removeTaskArgs*>(arg);
        ServerArgs* sargs = static_cast<ServerArgs*>(server_arg);
        // Simplification: no actual remove implemented
        if (result_buffer) *static_cast<uint64_t*>(result_buffer) = 0;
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
  bool doWorkOptimistically(Key k, TaskFunc task_func, ClientArgs* task_arg, TaskType task_type) {
    int restartCount = 0;
    bool opread = false;
  restart:
    if (restartCount++) yield(restartCount);
    bool needRestart = false;

    DEFINE_CONTEXT(q_);
    domcs::DOMCSQNode* q = &q_;
    UnsafeNodeStack read_nodes;
    uint64_t versionNode = OMCSLock::kInvalidVersion;
    NodeBase *node = root;
    if (node->getType() == PageType::BTreeInner) {
      versionNode = node->readLockOrRestart(needRestart);
      if (needRestart) goto restart;
    } else {
      bool acquired = false;  
      opread = node->writeLockOrBeginOrDelegate(q, task_func, task_arg, sizeof(*task_arg), acquired);
      if(!acquired) {
          
#ifdef BTREE_DOMCS_RETURN_AFTER_RESPONSE

        while(!q->is_response_ready()) {
            _mm_pause();
        }
        bool success = *static_cast<uint64_t*>(q->get_response_ptr()) == 1;
        if(success) {
            return true; 
        } else {
            goto restart; 
        }
#else
        // Task has been delegated, just return
        return true;
#endif 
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
        opread = next->writeLockOrBeginOrDelegate(q, task_func, task_arg, sizeof(*task_arg), acquired);
        if(!acquired) {
#ifdef BTREE_DOMCS_RETURN_AFTER_RESPONSE
        while(!q->is_response_ready()) {
            _mm_pause();
        }
        bool success = *static_cast<uint64_t*>(q->get_response_ptr()) == 1;
        if(success) {
            return true; 
        } else {
            goto restart; 
        }
#else
            // Task has been delegated, just return
            return true; 
#endif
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
      
      if(q->get_next() != nullptr) {
#if defined(OMCS_OP_READ)
      if(opread) {
        node->writeLockTurnOffOpRead();
      }
#endif
            switch (task_type) {
                case TaskType::Insert:
                    leaf->insert(static_cast<InsertTaskArgs*>(task_arg)->k, static_cast<InsertTaskArgs*>(task_arg)->v);
                    break;
                case TaskType::Update:
                    leaf->update(static_cast<updateTaskArgs*>(task_arg)->k, static_cast<updateTaskArgs*>(task_arg)->v);
                    break;
                case TaskType::Remove:
                    // Currently no remove implementation
                    break;
            }
            node->writeUnlock(q);
            return true;
      }

      uint64_t task_result_buffer = 0; 
#ifdef BTREE_DOMCS_COLLECT_AND_BATCH
      ServerArgs sargs;
      sargs.data_map = std::unordered_map<Key, std::pair<TaskType, Value>>();
      sargs.insert_cnt = 0;
      task_func(task_arg, &task_result_buffer, &sargs); 
      int max_insert = leaf->maxEntries - leaf->count;
      int cnt = 0;
      while(max_insert - 1 > sargs.insert_cnt && cnt < MAX_DELEGATED_TASKS) {
        cnt++;
        bool success = false;
        if(q->get_next() == nullptr) {
            break;
        }
        q = node->doTaskAndMoveNext(q, success, &sargs);
        if(success == false) {
            break;
        }
      }
#else
#ifdef OMCS_OP_READ
        if(opread) {
        node->writeLockTurnOffOpRead();
        }
#endif
      ServerArgs server_args;
      server_args.leaf = leaf;
      task_func(task_arg, &task_result_buffer, &server_args);
      int cnt = 0;
      while(!server_args.leaf->isFull() && cnt < MAX_DELEGATED_TASKS) {
        cnt++;
        bool success = false;
        if(q->get_next() == nullptr) {
            break;
        }
        q = node->doTaskAndMoveNext(q, success, &server_args);
        if(success == false) {
            break;
        }
      }
#endif

#ifdef BTREE_DOMCS_COLLECT_AND_BATCH
#ifdef OMCS_OP_READ
        if(opread) {
        node->writeLockTurnOffOpRead();
        }
#endif
      for(const auto& [key, val_pair] : sargs.data_map) {
          switch (val_pair.first) {
              case TaskType::Insert:
                  leaf->insert(key, val_pair.second);
                  break;
              case TaskType::Update:
                  leaf->update(key, val_pair.second);
                  break;
              case TaskType::Remove:
                  // Currently no remove implementation
                  break;
          }
      }
#endif
      node->writeUnlock(q);
      return task_result_buffer == 1;
    }
  } // End doWorkOptimistically

  bool insert(Key k, Value v) {
      InsertTaskArgs args;
      args.k = k;
      args.v = v;
      return doWorkOptimistically(k, insertTask, &args, TaskType::Insert);
  }

  bool remove(Key k) {
      removeTaskArgs args;
      args.k = k;
      return doWorkOptimistically(k, removeTask, &args, TaskType::Remove);
  }

  bool update(Key k, Value v) {
      updateTaskArgs args;
      args.k = k;
      args.v = v;
      return doWorkOptimistically(k, updateTask, &args, TaskType::Update);
  }
};

}

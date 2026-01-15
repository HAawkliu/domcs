#include <vector>
#include <thread>
#include <iostream>
#include <random>
#include <atomic>
#include <chrono>

// Ensure these macros are set via CMake or defined here if compiling manually
// #define DOMCS_LOCK
// #define OMCS_OFFSET
// #define OMCS_OFFSET_NUMA_QNODE
// #define OMCS_OP_READ
// #define BTREE_DOMCS_LEAF

#include "indexes/BTreeOLC/BTreeDOMCSLeaf.h"

#include "latches/OMCSOffset.h"

using Key = uint64_t;
using Value = uint64_t;

std::atomic<int> completed_threads{0};

void worker(btreeolc::BTreeDOMCSLeaf<Key, Value>* tree, int id, int num_ops) {
#ifdef OMCS_OFFSET
    offset::reset_tls_qnodes();
#endif
    std::mt19937 gen(id * 12345); // Deterministic seed per thread
    std::uniform_int_distribution<uint64_t> dist(1, 100000000);
    
    auto start = std::chrono::steady_clock::now();
    for(int i=0; i<num_ops; ++i) {
        uint64_t k = dist(gen);
        tree->insert(k, k);
        if (i > 0 && i % 10000 == 0) {
             auto now = std::chrono::steady_clock::now();
             auto dur = std::chrono::duration_cast<std::chrono::seconds>(now - start).count();
             std::cout << "Thread " << id << " inserted " << i << " items (" << i/std::max(1L, dur) << " ops/s)" << std::endl;
        }
    }
    completed_threads++;
}

int main(int argc, char** argv) {
    // Basic argument parsing
    int num_threads = 40;
    int num_ops = 1000000;
    
    if (argc > 1) num_threads = std::atoi(argv[1]);
    if (argc > 2) num_ops = std::atoi(argv[2]);

#ifdef OMCS_OFFSET
    offset::init_qnodes();
#endif

    std::cout << "Initializing BTreeDOMCSLeaf..." << std::endl;
    btreeolc::BTreeDOMCSLeaf<Key, Value> tree;
    
    std::cout << "Starting " << num_threads << " threads, each doing " << num_ops << " inserts..." << std::endl;
    
    std::vector<std::thread> threads;
    for(int i=0; i<num_threads; ++i) {
        threads.emplace_back(worker, &tree, i, num_ops);
    }
    
    // Monitor loop
    while (completed_threads < num_threads) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    
    for(auto& t : threads) {
        t.join();
    }
    
    std::cout << "All threads completed successfully." << std::endl;
    return 0;
}

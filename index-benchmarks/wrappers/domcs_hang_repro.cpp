#include <vector>
#include <thread>
#include <iostream>
#include <random>
#include <atomic>
#include <chrono>


#include "indexes/BTreeOLC/BTreeDOMCSLeaf.h"

#include "latches/OMCSOffset.h"

using Key = uint64_t;
using Value = uint64_t;

#include <algorithm>
#include <cstdlib>


#include "indexes/BTreeOLC/BTreeDOMCSLeaf.h"

#include "latches/OMCSOffset.h"

using Key = uint64_t;
using Value = uint64_t;

std::atomic<bool> stop_flag{false};

void load_worker(btreeolc::BTreeDOMCSLeaf<Key, Value>* tree, int id, int num_threads, uint64_t num_records) {
#ifdef OMCS_OFFSET
    offset::reset_tls_qnodes();
#endif
    // Split range
    uint64_t chunk = (num_records + num_threads - 1) / num_threads;
    uint64_t start = id * chunk;
    uint64_t end = std::min(start + chunk, num_records);

    for (uint64_t i = start; i < end; ++i) {
        tree->insert(i, i);
    }
}

void run_worker(btreeolc::BTreeDOMCSLeaf<Key, Value>* tree, int id, uint64_t num_records) {
#ifdef OMCS_OFFSET
    offset::reset_tls_qnodes();
#endif
    std::mt19937 gen(id * 98765 + 1); 
    std::uniform_int_distribution<uint64_t> dist(0, num_records - 1);
    std::uniform_int_distribution<int> percent(0, 99);

    // Pick a fixed key for high contention (e.g. middle of range)
    const uint64_t HOT_KEY = num_records / 2;

    while (!stop_flag.load(std::memory_order_relaxed)) {
        uint64_t k;
        // 95% probability to access the HOT_KEY to cause high contention
        if (percent(gen) < 95) {
            k = HOT_KEY;
        } else {
            k = dist(gen);
        }
        // Update
        tree->update(k, k + 1); 
    }
}

int main(int argc, char** argv) {
    int num_threads = 40;
    int seconds = 10;
    uint64_t num_records = 1000000;

    if (argc > 1) num_threads = std::atoi(argv[1]);
    if (argc > 2) seconds = std::atoi(argv[2]);
    if (argc > 3) num_records = std::atol(argv[3]);

#ifdef OMCS_OFFSET
    offset::init_qnodes();
#endif

    std::cout << "Initializing BTreeDOMCSLeaf..." << std::endl;
    // Using pointer to ensure clean destruction if needed, but stack is fine
    btreeolc::BTreeDOMCSLeaf<Key, Value> tree;
    
    std::cout << "Loading " << num_records << " records with " << num_threads << " threads..." << std::endl;
    {
        std::vector<std::thread> load_threads;
        for(int i=0; i<num_threads; ++i) {
            load_threads.emplace_back(load_worker, &tree, i, num_threads, num_records);
        }
        for(auto& t : load_threads) {
            t.join();
        }
    }
    std::cout << "Load complete." << std::endl;
    
    std::cout << "Starting benchmark: " << num_threads << " threads updating for " << seconds << " seconds..." << std::endl;
    
    stop_flag.store(false);
    std::vector<std::thread> run_threads;
    for(int i=0; i<num_threads; ++i) {
        run_threads.emplace_back(run_worker, &tree, i, num_records);
    }
    
    // Run for specified duration
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    
    std::cout << "Stopping..." << std::endl;
    stop_flag.store(true);
    
    for(auto& t : run_threads) {
        t.join();
    }
    
    std::cout << "Benchmark completed successfully." << std::endl;
    return 0;
}

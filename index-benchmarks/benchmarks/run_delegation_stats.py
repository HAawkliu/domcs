import os
import re
import csv
import subprocess
import time

# Configuration
BUILD_DIR = "build"
WRAPPER_DIR = "wrappers"
PIBENCH_EXEC = "_deps/pibench-build/src/PiBench"

# Wrappers to test (using the newly created _record variants)
WRAPPERS = {
    "DOMCS": "libbtreedomcs_leaf_record_wrapper.so",
    "DOMCS Return After Check": "libbtreedomcs_leaf_return_after_response_record_wrapper.so",
    "DOMCS Batch": "libbtreedomcs_leaf_collect_and_batch_record_wrapper.so",
    "DOMCS Batch After Check": "libbtreedomcs_leaf_collect_response_after_batch_record_wrapper.so"
}

# Threads to test
THREADS = [5, 10, 20, 30, 40, 50, 60, 80]

# Benchmark parameters
BASE_PARAMS = [
    "--mode=time",
    "--pcm=False",
    "--records=100000000",
    "--seconds=10",
    "--skip_verify=True",
    "--apply_hash=False"
]

WORKLOADS = {
    "Balanced-Skewed": ["--read_ratio=0.5", "--update_ratio=0.5", "--distribution=SELFSIMILAR", "--skew=0.2"],
    "UpdateOnly-Skewed": ["--read_ratio=0.0", "--update_ratio=1.0", "--distribution=SELFSIMILAR", "--skew=0.2"],
    "Balanced-Uniform": ["--read_ratio=0.5", "--update_ratio=0.5", "--distribution=UNIFORM"]
}

LOG_FILE = "delegation_stats.log"
OUTPUT_CSV_DIR = "/home/wq/HawkLiu/optiql/plots/index/DOMCS_data/"

def parse_log_file(filepath):
    """
    Parses the delegation_stats.log file.
    Expected format: 
    Thread 14023948293: Sessions: 1542, Delegated: 4500, Avg: 2.91, ChainAvg: 5.2
    
    Filters out rows where Delegated is very small (< 100), which usually indicates the load phase.
    """
    if not os.path.exists(filepath):
        return 0.0, 0.0

    total_avg = 0.0
    total_chain_avg = 0.0
    count = 0

    with open(filepath, 'r') as f:
        for line in f:
            # Simple regex/split parsing
            try:
                parts = line.split(',')
                # Delegated: 4500
                delegated_val = int(parts[1].strip().split(':')[1])
                # Avg: 2.91
                avg_val = float(parts[2].strip().split(':')[1])
                # ChainAvg: 5.2
                chain_avg_val = float(parts[3].strip().split(':')[1])
                
                # Filter out load phase threads based on delegated count
                if delegated_val < 100:
                    continue

                total_avg += avg_val
                total_chain_avg += chain_avg_val
                count += 1
            except Exception as e:
                # print(f"Skipping malformed line: {line.strip()}")
                continue
    
    if count == 0:
        return 0.0, 0.0
        
    return total_avg / count, total_chain_avg / count

def run_experiment():
    # Ensure build dir exists
    build_path = "/home/wq/HawkLiu/optiql/index-benchmarks/build"
    
    if not os.path.exists(build_path):
        print(f"Error: Build directory {build_path} does not exist.")
        return

    # Iterate over workload types
    for workload_name, workload_params in WORKLOADS.items():
        output_csv = os.path.join(OUTPUT_CSV_DIR, f"delegation_summary_{workload_name}.csv")
        print(f"=== Starting Workload: {workload_name} ===")
        
        with open(output_csv, 'w', newline='') as csvfile:
            fieldnames = ['wrapper', 'threads', 'avg_delegation', 'avg_chain_length']
            writer = csv.DictWriter(csvfile, fieldnames=fieldnames)
            writer.writeheader()

            for wrapper_name, lib_name in WRAPPERS.items():
                for t in THREADS:
                    print(f"Running {wrapper_name} ({workload_name}) with {t} threads...")
                    
                    # Construct command
                    pibench_path = os.path.join(".", PIBENCH_EXEC)
                    lib_path = os.path.join(".", WRAPPER_DIR, lib_name)
                    
                    cmd = [pibench_path, lib_path] + BASE_PARAMS + workload_params + [f"--threads={t}"]
                    
                    # Cleanup previous log
                    log_path = os.path.join(build_path, LOG_FILE)
                    if os.path.exists(log_path):
                        os.remove(log_path)
                    
                    try:
                        subprocess.run(cmd, cwd=build_path, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    except subprocess.CalledProcessError as e:
                        print(f"Error running benchmark: {e}")
                        continue

                    # Parse results
                    avg_del, avg_chain = parse_log_file(log_path)
                    
                    print(f"  -> Avg: {avg_del:.4f}, ChainAvg: {avg_chain:.4f}")
                    
                    row = {
                        'wrapper': wrapper_name,
                        'threads': t,
                        'avg_delegation': avg_del,
                        'avg_chain_length': avg_chain
                    }
                    writer.writerow(row)
                    csvfile.flush() 

        print(f"Finished {workload_name}. Results saved to {output_csv}\n")

    print(f"All experiments completed.")

if __name__ == "__main__":
    run_experiment()

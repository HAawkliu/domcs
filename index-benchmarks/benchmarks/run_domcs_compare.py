#!/usr/bin/env python3

from math import prod
import os
import subprocess
import re
import pandas as pd
import numpy as np
import sys

pd.options.display.max_columns = None
pd.options.display.max_rows = None

# Base repo directory assumes this script is in optiql/index-benchmarks/benchmarks or similar
# Adjust as necessary if you place it elsewhere.
# Current path: /home/wq/HawkLiu/optiql/index-benchmarks/scripts/run_domcs_compare.py
base_repo_dir = '/home/wq/HawkLiu/optiql'
sys.path.append(base_repo_dir)
# Assuming common/numa.py exists there
from common.numa import NUM_SOCKETS, NUM_CORES

data_dir = '/home/wq/HawkLiu/optiql/plots/index/DOMCS_data'

class PiBenchExperiment:
    NUM_REPLICATES = 5  # User requested 5 repeats
    opTypes = ['Insert', 'Read', 'Update', 'Remove', 'Scan']
    finishTypes = ['completed', 'succeeded']

    def __init__(self, exp_name, index, wrapper_bin, dense, **kwargs):
        self.name = exp_name
        self.index = index
        self.wrapper_bin = wrapper_bin
        self.pibench_args = []
        self.results = []
        kwargs['skip_verify'] = True
        kwargs['apply_hash'] = not dense

        self.kwargs = kwargs
        for k, w in kwargs.items():
            self.pibench_args.append('--{}={}'.format(k, w))

        def get_numactl_command(threads):
            upto = (threads + NUM_CORES - 1) // NUM_CORES
            upto = min(upto, NUM_SOCKETS)
            sockets = ','.join(map(str, range(upto)))
            return ['numactl', f'--membind={sockets}']

        self.numactl = get_numactl_command(kwargs['threads'])

    def run(self, ith, idx, total):
        # We assume pibench_bin is set on the class already
        commands = [*self.numactl, PiBenchExperiment.pibench_bin,
                    self.wrapper_bin, *self.pibench_args]
        
        print(f'Executing ({idx}/{total}):', ' '.join(commands))
        result_text = None
        
        # Check if output file already exists to skip
        out_file_path = os.path.join(data_dir, f'{self.name}.raw', f'{self.index}-{self.kwargs["threads"]}-{ith}.out')
        skipped = False
        if os.path.exists(out_file_path):
            skipped = True
            print('Skipping (already exists)')

        result = None
        if not skipped:
            # Ensure dynamic linker paths
            env = os.environ.copy()
            build_dir = os.path.abspath(os.path.join(os.path.dirname(self.wrapper_bin), '..'))
            ld_dirs = [
                os.path.join(build_dir, 'lib'),
                os.path.join(build_dir, 'wrappers'),
                os.path.join(build_dir, 'indexes'),
                os.path.join(build_dir, 'latches'),
                os.path.join(build_dir, 'bin'),
                os.path.join(build_dir, '_deps', 'pibench-build', 'lib'),
            ]
            ld_dirs = [d for d in ld_dirs if os.path.isdir(d)]
            existing_ld = env.get('LD_LIBRARY_PATH', '')
            new_ld = ':'.join(ld_dirs + ([existing_ld] if existing_ld else []))
            env['LD_LIBRARY_PATH'] = new_ld

            result = subprocess.run(
                commands, capture_output=True, text=True, env=env,
            )
            result_text = (result.stdout or '') + (('\n' + result.stderr) if result.stderr else '')
        else:
            with open(out_file_path, 'r') as f:
                result_text = f.read()

        def parse_output(text):
            results = pd.DataFrame(
                index=PiBenchExperiment.opTypes, columns=PiBenchExperiment.finishTypes)
            for opType in PiBenchExperiment.opTypes:
                for finishType in PiBenchExperiment.finishTypes:
                    pattern = r'\s+\-\s{}\s{}\:\s(.+)\sops'.format(
                        opType, finishType)
                    for line in text.split('\n'):
                        m = re.match(pattern, line)
                        if m:
                            throughput = float(m.group(1))
                            print('{} {} throughput: {}'.format(
                                opType, finishType, throughput))
                            results.loc[opType, finishType] = throughput
                            break
                    else:
                        # Only warn if it's not a skipping case or if we expect output
                        # Silence warning for brevity if needed
                        results.loc[opType, finishType] = float('NaN')
            return results

        self.results.append(parse_output(result_text))
        
        if not skipped:
            # Ensure folder exists
            os.makedirs(os.path.dirname(out_file_path), exist_ok=True)
            with open(out_file_path, 'w') as f:
                f.write(result_text)

gl_df_columns = ['exp', 'name'] + [f'{opType}-ratio' for opType in PiBenchExperiment.opTypes] + ['key-type', 'distribution', 'skew-factor'] + ['index', 'thread', 'replicate'] + PiBenchExperiment.finishTypes + [
    f'{opType}-{finishType}' for opType in PiBenchExperiment.opTypes for finishType in PiBenchExperiment.finishTypes]

dataframe = pd.DataFrame(columns=gl_df_columns)

def run_all_experiments(expname, name, indexes, labels, threads, dense=True, *args, **kwargs):
    if not dense:
        name = f'{name}-sparse'
    else:
        name = f'{name}-dense'

    repo_dir = os.path.join(base_repo_dir, 'index-benchmarks')
    pibench_bin = os.path.join(repo_dir, 'build/_deps/pibench-build/src/PiBench')

    if not os.path.isfile(pibench_bin):
        print(f'PiBench binary not found at {pibench_bin}')
        return

    PiBenchExperiment.pibench_bin = pibench_bin
    experiments = []

    assert(len(indexes) == len(labels))

    try:
        os.makedirs(os.path.join(data_dir, f'{name}.raw'), exist_ok=True)
    except:
        pass

    for index in indexes:
        # Assuming wrappers are in build/wrappers/
        wrapper_bin = os.path.join(repo_dir, 'build/wrappers/lib{}_wrapper.so'.format(index))
        for t in threads:
            experiments.append(PiBenchExperiment(
                name, index, wrapper_bin, dense, mode='time', pcm=False,
                threads=t, **kwargs))

    # Run loop
    for i in range(PiBenchExperiment.NUM_REPLICATES):
        for j, exp in enumerate(experiments):
            exp.run(i + 1, i * len(experiments) + j + 1, len(experiments) * PiBenchExperiment.NUM_REPLICATES)

    # Process results
    df_columns = ['index', 'thread', 'replicate'] + PiBenchExperiment.finishTypes + [
        f'{opType}-{finishType}' for opType in PiBenchExperiment.opTypes for finishType in PiBenchExperiment.finishTypes]
    objs = []

    for exp, (index, t) in zip(experiments, [(index, t) for index in indexes for t in threads]):
        for rid, results in enumerate(exp.results):
            exp_result_digest = results.sum(axis=0).to_numpy().tolist()
            exp_result_raw = results.to_numpy().flatten().tolist()
            row = pd.DataFrame(
                [[index, t, rid+1, *exp_result_digest, *exp_result_raw]], columns=df_columns)
            objs.append(row)

    if not objs:
        return

    df = pd.concat(objs, ignore_index=True)
    df.to_csv(os.path.join(data_dir, f'{expname}-{name}.csv'))

    plotFinishType = 'succeeded'
    def rstddev(x):
        return np.std(x, ddof=1) / np.mean(x) * 100 if np.mean(x) > 0 else 0
    
    df_digest = df.groupby(['index', 'thread']).agg(
        ['mean', 'min', 'max', rstddev])[plotFinishType]
    print("\nSummary Digest:")
    print(df_digest)
    df_digest.to_csv(os.path.join(data_dir, f'{expname}-{name}-digest.csv'))

    # Metadata columns
    insert_ratio = kwargs.get('insert_ratio', 0.0)
    read_ratio = kwargs.get('read_ratio', 1.0)
    update_ratio = kwargs.get('update_ratio', 0.0)
    remove_ratio = kwargs.get('remove_ratio', 0.0)
    scan_ratio = kwargs.get('scan_ratio', 0.0)

    df['exp'] = expname
    df['name'] = name
    df['Insert-ratio'] = insert_ratio
    df['Read-ratio'] = read_ratio
    df['Update-ratio'] = update_ratio
    df['Remove-ratio'] = remove_ratio
    df['Scan-ratio'] = scan_ratio
    
    dist_str = kwargs.get('distribution', 'UNIFORM')
    if dist_str == 'UNIFORM':
        df['distribution'] = 'uniform'
        df['skew-factor'] = 0
    elif dist_str == 'SELFSIMILAR':
        df['distribution'] = 'selfsimilar'
        df['skew-factor'] = kwargs.get('skew', 0)
    
    if dense:
        df['key-type'] = 'dense-int'
    else:
        df['key-type'] = 'sparse-int'

    # Append to global dataframe
    global dataframe
    # Ensure columns alignment
    df = df.reindex(columns=gl_df_columns)
    dataframe = pd.concat([dataframe, df], ignore_index=True)

if __name__ == '__main__':
    NUM_RECORDS = 100_000_000
    SECONDS = 10
    
    # Ensure data directory exists
    os.makedirs(data_dir, exist_ok=True)

    # Indexes to compare
    indexes = [
        'btreedomcs_leaf',
        'btreedomcs_leaf_return_after_response',
        'btreedomcs_leaf_collect_and_batch',
        'btreedomcs_leaf_collect_response_after_batch',
        'btreeomcs_leaf_op_read',  # Baseline OMCSlatch for reference
    ]
    labels = [
        'BTree DOMCS',
        'BTree DOMCS (Ret)',
        'BTree DOMCS (Batch)',
        'BTree DOMCS (RespBatch)',
        'BTree OPTIQL (Baseline)',
    ]
    
    # Threads config
    threads = [1, 2, 5, 10, 16, 20, 30, 40, 50, 60, 70, 80]

    print("Running DOMCS Comparison Benchmarks (Scalability)...")
    
    # 1. Update Only (SelfSimilar Skew=0.2)
    run_all_experiments('DOMCS-Compare', 'Update-only-selfsimilar', indexes, labels, threads, 
                        records=NUM_RECORDS, seconds=SECONDS, dense=True,
                        read_ratio=0.0, update_ratio=1.0, distribution='SELFSIMILAR', skew=0.2)

    # 2. Write Heavy (Read 20%, Update 80%, SelfSimilar Skew=0.2)
    run_all_experiments('DOMCS-Compare', 'Write-heavy-selfsimilar', indexes, labels, threads, 
                        records=NUM_RECORDS, seconds=SECONDS, dense=True,
                        read_ratio=0.2, update_ratio=0.8, distribution='SELFSIMILAR', skew=0.2)

    # 3. Balanced 50/50 (SelfSimilar Skew=0.2)
    run_all_experiments('DOMCS-Compare', 'Balanced-selfsimilar', indexes, labels, threads, 
                        records=NUM_RECORDS, seconds=SECONDS, dense=True,
                        read_ratio=0.5, update_ratio=0.5, distribution='SELFSIMILAR', skew=0.2)
    
    # 4. Read Heavy (Read 80%, Update 20%, SelfSimilar Skew=0.2)
    run_all_experiments('DOMCS-Compare', 'Read-heavy-selfsimilar', indexes, labels, threads, 
                        records=NUM_RECORDS, seconds=SECONDS, dense=True,
                        read_ratio=0.8, update_ratio=0.2, distribution='SELFSIMILAR', skew=0.2)

    # 5. Balanced (Uniform)
    run_all_experiments('DOMCS-Compare', 'Balanced-uniform', indexes, labels, threads, 
                        records=NUM_RECORDS, seconds=SECONDS, dense=True,
                        read_ratio=0.5, update_ratio=0.5, distribution='UNIFORM')                    

    print("Running DOMCS Page Size Benchmarks...")
    
    # Page Size Tests
    base_indexes = [
        'btreedomcs_leaf',
        'btreedomcs_leaf_return_after_response',
        'btreedomcs_leaf_collect_and_batch',
        'btreedomcs_leaf_collect_response_after_batch',
        'btreeomcs_leaf_op_read', 
    ]
    
    base_labels_map = {
        'btreedomcs_leaf': 'BTree DOMCS',
        'btreedomcs_leaf_return_after_response': 'BTree DOMCS (Ret)',
        'btreedomcs_leaf_collect_and_batch': 'BTree DOMCS (Batch)',
        'btreedomcs_leaf_collect_response_after_batch': 'BTree DOMCS (RespBatch)',
        'btreeomcs_leaf_op_read': 'BTree OPTIQL (Baseline)'
    }

    # Matches CMake suffixes
    page_size_suffices = ['', '_512', '_1K', '_2K', '_4K', '_8K', '_16K']
    
    ps_indexes = []
    ps_labels = []

    for base in base_indexes:
        for suffix in page_size_suffices:
            ps_indexes.append(base + suffix)
            lbl = base_labels_map[base]
            s_lbl = suffix if suffix else " (Default)"
            ps_labels.append(f"{lbl} {s_lbl}")

    # Low thread count or high? Usually page size impact is seen at high scalability or specific contention.
    # run.py used 40 threads. We will stick to 40.
    ps_threads = [40]

    # Write-heavy
    run_all_experiments('DOMCS-PageSize', 'Write-heavy-selfsimilar', ps_indexes, ps_labels, ps_threads, 
                        records=NUM_RECORDS, seconds=SECONDS, dense=True,
                        read_ratio=0.2, update_ratio=0.8, distribution='SELFSIMILAR', skew=0.2)

    # Read-heavy
    run_all_experiments('DOMCS-PageSize', 'Read-heavy-selfsimilar', ps_indexes, ps_labels, ps_threads, 
                        records=NUM_RECORDS, seconds=SECONDS, dense=True,
                        read_ratio=0.8, update_ratio=0.2, distribution='SELFSIMILAR', skew=0.2)

    # Balanced
    run_all_experiments('DOMCS-PageSize', 'Balanced-selfsimilar', ps_indexes, ps_labels, ps_threads, 
                        records=NUM_RECORDS, seconds=SECONDS, dense=True,
                        read_ratio=0.5, update_ratio=0.5, distribution='SELFSIMILAR', skew=0.2)

    print("All benchmarks completed.")
    print(f"Results saved to {data_dir}")

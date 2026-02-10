#!/usr/bin/env python3

from math import prod
import os
import subprocess
import re
import pandas as pd
import matplotlib.pyplot as plt
import matplotlib.ticker as ticker
from matplotlib.ticker import MaxNLocator
import matplotlib.patches as mpatches
import seaborn as sns
import numpy as np
from IPython import embed
from utils import savefig

pd.options.display.max_columns = None
pd.options.display.max_rows = None

# NUMA configuration based on user input
# NUMA node0 CPU(s):      0-27,56-83
# NUMA node1 CPU(s):      28-55,84-111
# Physical cores: 56 (0-55)
# Logical cores (Hyperthreads): 56 (56-111)

# Threads configuration for plotting
threads = [1, 2, 5, 10, 16, 20, 30, 40, 50, 60, 70, 80]
x_labels = [1, 20, 40, 60, 80]

# DOMCS variants to compare (Base names for page size, Full names for scalability if needed)
# Order: DOMCS variants then Baseline
indexes = [
    'btreedomcs_leaf_4K',
    # 'btreedomcs_leaf_return_after_response',
    # 'btreedomcs_leaf_collect_and_batch',
    # 'btreedomcs_leaf_collect_response_after_batch',
    'btreeomcs_leaf_op_read_4K',
]
labels = [
    'DOMCS',
    # 'DOMCS (Ret)',
    # 'DOMCS (Batch)',
    # 'DOMCS (RespBatch)',
    'OptiQL (Baseline)',
]

markers = ['x', 'o'] 

def prepare_scalability_plot(ax, df, title, show_ylabel=False):
    ax.yaxis.set_major_locator(MaxNLocator(5))
    
    # Filter and plot each index
    for i, index in enumerate(indexes):
        # Subset data
        line = df[df['index'] == index]
        if line.empty:
            print(f"Warning: No data for index {index}")
            continue
            
        sns.lineplot(data=line, x='thread', y='mean',
                            marker=markers[i], markersize=8,
                            linewidth=1.5, markeredgecolor='black', markeredgewidth=0.5,
                            ax=ax, label=labels[i], legend=False)

    ax.set_xticks(x_labels)
    ax.grid(axis='y', alpha=0.4)
    
    # Add Shaded regions for NUMA/HT (Assuming 28/56 setup from comments)
    ax.axvspan(28, 56, facecolor='0.2', alpha=0.10) # Cross Socket
    ax.axvspan(56, 112, facecolor='0.2', alpha=0.20) # Hyperthreading
    
    ax.set_xlabel("Threads")
    if show_ylabel:
        ax.set_ylabel("Throughput (Million ops/s)")
    else:
            ax.set_ylabel("")
    
    ax.set_xlim([0, 85]) # Adjusted for max thread 80
    ax.set_title(title, fontsize=11)
    
    # Format Y axis
    ticks_y = ticker.FuncFormatter(lambda x, pos: '{0:g}'.format(x/1e6))
    ax.yaxis.set_major_formatter(ticks_y)
    ax.set_ylim(bottom=0)

def plot_domcs_scalability():
    print("Plotting Scalability...")
    nrows = 1
    ncols = 5

    filenames = [
        ('DOMCS-Compare-Write-heavy-selfsimilar-dense-digest.csv', 'Write-Heavy (Skewed)'),
        ('DOMCS-Compare-Read-heavy-selfsimilar-dense-digest.csv', 'Read-Heavy (Skewed)'),
        ('DOMCS-Compare-Balanced-selfsimilar-dense-digest.csv', 'Balanced (Skewed)'),
        ('DOMCS-Compare-Update-only-selfsimilar-dense-digest.csv', 'Update-only (Skewed)'),
        ('DOMCS-Compare-Balanced-uniform-dense-digest.csv', 'Balanced (Uniform)'),
    ]

    fig, axs = plt.subplots(nrows, ncols)
    fig.set_size_inches(20.0, 4.0, forward=True) 
    fig.subplots_adjust(wspace=0.25)

    for i, (fname, title) in enumerate(filenames):
        path = os.path.join('DOMCS_data', fname)
        if os.path.exists(path):
            df = pd.read_csv(path)
            prepare_scalability_plot(axs[i], df, title, show_ylabel=(i==0))
        else:
            print(f"Skipping {fname} (Not found)")
            axs[i].set_title(f"{title} (No Data)")
            axs[i].set_axis_off()

    # Legend
    lines, _ = axs[0].get_legend_handles_labels()
    fig.legend(lines, labels, loc='lower center', bbox_to_anchor=(
        0.5, 0.02), ncol=len(labels), frameon=False)
    
    fig.subplots_adjust(left=0.04, right=0.99, bottom=0.20, top=0.9, wspace=0.25)
    savefig(plt, 'DOMCS-Comparison-Scalability')


def get_page_size(idx_name):
    if idx_name.endswith('_16K'): return 16384
    if idx_name.endswith('_8K'): return 8192
    if idx_name.endswith('_4K'): return 4096
    if idx_name.endswith('_2K'): return 2048
    if idx_name.endswith('_1K'): return 1024
    if idx_name.endswith('_512'): return 512
    return 256

def get_method(idx_name):
    # Remove suffixes
    name = re.sub(r'(_512|_1K|_2K|_4K|_8K|_16K)$', '', idx_name)
    return name

def prepare_pagesize_plot(ax, df_raw, title, show_ylabel=False):
    ax.yaxis.set_major_locator(MaxNLocator(5))
    
    # Process dataframe
    df = df_raw.copy()
    df['PageSize'] = df['index'].apply(get_page_size)
    df['Method'] = df['index'].apply(get_method)

    # Filter and plot each base index
    for i, index in enumerate(indexes): # indexes are base names
        line = df[df['Method'] == index].sort_values('PageSize')
        if line.empty:
            continue
        
        sns.lineplot(data=line, x='PageSize', y='mean',
                            marker=markers[i], markersize=8,
                            linewidth=1.5, markeredgecolor='black', markeredgewidth=0.5,
                            ax=ax, label=labels[i], legend=False)

    ax.set_xscale('log')
    # Custom ticks for page sizes
    page_sizes = [256, 512, 1024, 2048, 4096, 8192, 16384]
    ax.set_xticks(page_sizes)
    ax.set_xticklabels(['256', '512', '1K', '2K', '4K', '8K', '16K'])
    ax.grid(axis='y', alpha=0.4)
    
    ax.set_xlabel("Page Size (Bytes)")
    if show_ylabel:
        ax.set_ylabel("Throughput (Million ops/s)")
    else:
            ax.set_ylabel("")
    
    ax.set_title(title, fontsize=11)
    
    ticks_y = ticker.FuncFormatter(lambda x, pos: '{0:g}'.format(x/1e6))
    ax.yaxis.set_major_formatter(ticks_y)
    ax.set_ylim(bottom=0)


def plot_domcs_pagesize():
    print("Plotting Page Size...")
    nrows = 1
    ncols = 3

    filenames = [
        ('DOMCS-PageSize-Write-heavy-selfsimilar-dense-digest.csv', 'Write-Heavy (Skewed) @ 40T'),
        ('DOMCS-PageSize-Read-heavy-selfsimilar-dense-digest.csv', 'Read-Heavy (Skewed) @ 40T'),
        ('DOMCS-PageSize-Balanced-selfsimilar-dense-digest.csv', 'Balanced (Skewed) @ 40T'),
    ]

    fig, axs = plt.subplots(nrows, ncols)
    fig.set_size_inches(13.5, 4.0, forward=True) 
    fig.subplots_adjust(wspace=0.25)

    for i, (fname, title) in enumerate(filenames):
        path = os.path.join('DOMCS_data', fname)
        if os.path.exists(path):
            df = pd.read_csv(path)
            prepare_pagesize_plot(axs[i], df, title, show_ylabel=(i==0))
        else:
            print(f"Skipping {fname} (Not found)")
            axs[i].set_title(f"{title} (No Data)")
            axs[i].set_axis_off()

    # Legend
    lines, _ = axs[0].get_legend_handles_labels()
    fig.legend(lines, labels, loc='lower center', bbox_to_anchor=(
        0.5, 0.02), ncol=len(labels), frameon=False)
    
    fig.subplots_adjust(left=0.06, right=0.98, bottom=0.20, top=0.9, wspace=0.25)
    savefig(plt, 'DOMCS-Comparison-PageSize')


if __name__ == '__main__':
    # Matplotlib settings
    plt.rcParams.update({'font.size': 10})
    plt.rcParams["font.family"] = "serif"

    plot_domcs_scalability()
    plot_domcs_pagesize()


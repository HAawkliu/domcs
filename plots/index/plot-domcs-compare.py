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
threads = [1, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110]
x_labels = [1, 28, 56, 84, 112]

# DOMCS variants to compare
indexes = [
    'btreeomcs_leaf_op_read',
    # 'btreedomcs_leaf',
    'btreedomcs_leaf_return_after_response',
    # 'btreedomcs_leaf_collect_and_batch',
    'btreedomcs_leaf_collect_response_after_batch'
]
labels = [
    'OptiQL',
    'DOMCS',
    # 'DOMCS Return After Check',
    'DOMCS Batch',
    # 'DOMCS Batch Return After Check'
]

class PiBenchExperiment:
    NUM_REPLICATES = 3 

if __name__ == '__main__':
    # Function to plot DOMCS comparison
    def plot_domcs_comparison(key_type='dense-int'):
        # Data configuration
        nrows = 1
        ncols = 3 # Balanced-skew, Update-only-skew, Balanced-uniform

        # Load dataframes
        df_balanced_skew = pd.read_csv(os.path.join('DOMCS_data', 'DOMCS-Compare-Balanced-selfsimilar-dense-digest.csv'))
        df_update_skew = pd.read_csv(os.path.join('DOMCS_data', 'DOMCS-Compare-Update-only-selfsimilar-dense-digest.csv'))
        # Note: The third file might not exist yet if only 2 scripts were run, but user asked for it.
        # I'll try to load it, if it fails I'll let the user know, or I should have checked existence first.
        # Based on file listing it exists: DOMCS-Compare-Balanced-uniform-dense-digest.csv
        df_balanced_uniform = pd.read_csv(os.path.join('DOMCS_data', 'DOMCS-Compare-Balanced-uniform-dense-digest.csv'))
        
        # markers = ['x', 'o', 's', '^', 'D'] # Adjusted for 5 lines
        markers = ['x', 'o', 's'] # Adjusted for 4 lines
        titles = [
            'Balanced (Skewed)', 
            'Update-only (Skewed)',
            'Balanced (Uniform)'
        ]
        
        fig, axs = plt.subplots(nrows, ncols)
        fig.set_size_inches(13.5, 4.0, forward=True) # Widened for 3 columns
        fig.subplots_adjust(wspace=0.25)
        
        # Helper to process each subplot
        def process_subplot(ax, df, title_idx):
            ax.yaxis.set_major_locator(MaxNLocator(5))
            
            # Filter and plot each index
            for i, index in enumerate(indexes):
                line = df[df['index'] == index]
                sns.lineplot(data=line, x='thread', y='mean',
                                 marker=markers[i], markersize=8,
                                 linewidth=1.5, markeredgecolor='black', markeredgewidth=0.5,
                                 ax=ax, label=labels[i], legend=False)

            ax.set_xticks(x_labels)
            
            ax.grid(axis='y', alpha=0.4)
            
            # Add Shaded regions for NUMA/HT
            ax.axvspan(28, 56, facecolor='0.2', alpha=0.10) # Cross Socket
            ax.axvspan(56, 112, facecolor='0.2', alpha=0.20) # Hyperthreading
            
            ax.set_xlabel("Threads")
            if title_idx == 0:
                ax.set_ylabel("Throughput (Million ops/s)")
            else:
                 ax.set_ylabel("")
            
            ax.set_xlim([0, 112])
            ax.set_title(titles[title_idx], fontsize=11)
            
            # Format Y axis
            ticks_y = ticker.FuncFormatter(lambda x, pos: '{0:g}'.format(x/1e6))
            ax.yaxis.set_major_formatter(ticks_y)
            ax.set_ylim(bottom=0)

        # Plot 1: Balanced Skewed
        process_subplot(axs[0], df_balanced_skew, 0)
        
        # Plot 2: Update-only Skewed
        process_subplot(axs[1], df_update_skew, 1)

        # Plot 3: Balanced Uniform
        process_subplot(axs[2], df_balanced_uniform, 2)

        # Legend
        lines, _ = axs[0].get_legend_handles_labels()
        fig.legend(lines, labels, loc='lower center', bbox_to_anchor=(
            0.5, 0.02), ncol=len(labels), frameon=False)
        
        # Adjust layout
        fig.subplots_adjust(left=0.06, right=0.98, bottom=0.20, top=0.9, wspace=0.25)
        
        savefig(plt, 'DOMCS-Comparison')

    # Matplotlib settings
    plt.rcParams.update({'font.size': 10})
    # plt.rcParams['text.usetex'] = True
    # plt.rcParams['text.latex.preamble'] = '\\usepackage{libertine}\n\\usepackage{libertinust1math}\n\\usepackage[T1]{fontenc}'
    plt.rcParams["font.family"] = "serif"

    plot_domcs_comparison()

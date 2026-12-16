#!/usr/bin/env python3
import os
import sys

# Ensure matplotlib uses a local writable cache dir in sandbox
os.environ["MPLCONFIGDIR"] = "/tmp/matplotlib_cache"
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

def plot_single_trajectory(csv_path="results/simulation_trajectory.csv", out_dir="results"):
    if not os.path.exists(csv_path):
        print(f"File not found: {csv_path}")
        return

    # Load CSV data
    data = np.genfromtxt(csv_path, delimiter=",", names=True)
    time = data["time"]
    mid_price = data["mid_price"]
    as_pnl = data["as_pnl"]
    naive_pnl = data["naive_pnl"]
    as_inv = data["as_inventory"]
    naive_inv = data["naive_inventory"]
    as_bid = data["as_bid"]
    as_ask = data["as_ask"]
    as_res = data["as_reservation"]

    # 1. PnL & Mid-Price Plot
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(12, 8), sharex=True, gridspec_kw={'height_ratios': [2, 1]})
    
    ax1.plot(time, as_pnl, label="Avellaneda-Stoikov (Inventory-Aware)", color="#1f77b4", linewidth=2.0)
    ax1.plot(time, naive_pnl, label="Naive Fixed-Spread (same average spread)", color="#d62728", linewidth=1.8, linestyle="--")
    ax1.set_ylabel("Cumulative PnL ($)", fontsize=12, fontweight="bold")
    ax1.set_title("Market Maker PnL Trajectory: Avellaneda-Stoikov vs Naive Quoter", fontsize=14, fontweight="bold")
    ax1.grid(True, linestyle=":", alpha=0.6)
    ax1.legend(loc="upper left", fontsize=11, framealpha=0.9)

    ax2.plot(time, mid_price, color="#2ca02c", linewidth=1.5, label="Mid-Price $S_t$")
    ax2.set_xlabel("Time Horizon $t / T$", fontsize=12, fontweight="bold")
    ax2.set_ylabel("Mid Price ($)", fontsize=12, fontweight="bold")
    ax2.grid(True, linestyle=":", alpha=0.6)
    ax2.legend(loc="lower left", fontsize=11, framealpha=0.9)

    plt.tight_layout()
    pnl_out = os.path.join(out_dir, "pnl_trajectory.png")
    plt.savefig(pnl_out, dpi=200)
    plt.close()
    print(f"Generated {pnl_out}")

    # 2. Inventory Dynamics & Distribution Plot
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(14, 6))

    ax1.plot(time, as_inv, label="Avellaneda-Stoikov", color="#1f77b4", alpha=0.85, linewidth=1.5)
    ax1.plot(time, naive_inv, label="Naive Fixed-Spread (matched)", color="#d62728", alpha=0.75, linewidth=1.2, linestyle="--")
    ax1.axhline(0, color="black", linestyle=":", alpha=0.5)
    ax1.set_xlabel("Time Horizon $t / T$", fontsize=12, fontweight="bold")
    ax1.set_ylabel("Inventory Position $q_t$", fontsize=12, fontweight="bold")
    ax1.set_title("Inventory Trajectory Over Time", fontsize=13, fontweight="bold")
    ax1.grid(True, linestyle=":", alpha=0.6)
    ax1.legend(loc="upper right", fontsize=11)

    bins = np.linspace(min(np.min(as_inv), np.min(naive_inv)) - 2, max(np.max(as_inv), np.max(naive_inv)) + 2, 25)
    ax2.hist(as_inv, bins=bins, alpha=0.6, color="#1f77b4", label=rf"Avellaneda-Stoikov ($\sigma_q$={np.std(as_inv):.2f})", density=True)
    ax2.hist(naive_inv, bins=bins, alpha=0.5, color="#d62728", label=rf"Naive Matched ($\sigma_q$={np.std(naive_inv):.2f})", density=True)
    ax2.set_xlabel("Inventory $q$", fontsize=12, fontweight="bold")
    ax2.set_ylabel("Probability Density", fontsize=12, fontweight="bold")
    ax2.set_title("Inventory Distribution Histogram", fontsize=13, fontweight="bold")
    ax2.grid(True, linestyle=":", alpha=0.6)
    ax2.legend(loc="upper right", fontsize=11)

    plt.tight_layout()
    inv_out = os.path.join(out_dir, "inventory_distribution.png")
    plt.savefig(inv_out, dpi=200)
    plt.close()
    print(f"Generated {inv_out}")

    # 3. Avellaneda-Stoikov Quote Skewing Demonstration (Zoom on 500 steps)
    zoom_steps = min(500, len(time))
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(12, 7), sharex=True, gridspec_kw={'height_ratios': [2, 1]})

    ax1.plot(time[:zoom_steps], mid_price[:zoom_steps], "k--", label="Mid Price $S_t$", alpha=0.7)
    ax1.plot(time[:zoom_steps], as_res[:zoom_steps], color="#9467bd", label="Reservation Price $R(s,q,t)$", linewidth=1.8)
    ax1.plot(time[:zoom_steps], as_ask[:zoom_steps], color="#d62728", label="AS Ask Quote $r^a$", linewidth=1.2)
    ax1.plot(time[:zoom_steps], as_bid[:zoom_steps], color="#2ca02c", label="AS Bid Quote $r^b$", linewidth=1.2)
    ax1.set_ylabel("Price ($)", fontsize=12, fontweight="bold")
    ax1.set_title("Avellaneda-Stoikov Optimal Quote Skewing Mechanism", fontsize=14, fontweight="bold")
    ax1.grid(True, linestyle=":", alpha=0.6)
    ax1.legend(loc="upper left", fontsize=10, ncol=2)

    ax2.step(time[:zoom_steps], as_inv[:zoom_steps], color="#1f77b4", where="post", linewidth=1.5, label="Inventory $q_t$")
    ax2.axhline(0, color="gray", linestyle=":")
    ax2.set_xlabel("Time Horizon $t / T$", fontsize=12, fontweight="bold")
    ax2.set_ylabel("Inventory $q$", fontsize=12, fontweight="bold")
    ax2.grid(True, linestyle=":", alpha=0.6)
    ax2.legend(loc="upper right", fontsize=10)

    plt.tight_layout()
    skew_out = os.path.join(out_dir, "quote_skewing.png")
    plt.savefig(skew_out, dpi=200)
    plt.close()
    print(f"Generated {skew_out}")

def load_paths(csv_path):
    import csv
    by_strategy = {}
    with open(csv_path) as f:
        for row in csv.DictReader(f):
            by_strategy.setdefault(row["strategy"], []).append(row)
    def col(strategy, name):
        return np.array([float(r[name]) for r in by_strategy[strategy]])
    return by_strategy, col


def plot_monte_carlo(csv_path="results/monte_carlo_results.csv", out_dir="results"):
    if not os.path.exists(csv_path):
        print(f"File not found: {csv_path}")
        return

    _, col = load_paths(csv_path)
    groups = [("avellaneda_stoikov", "Avellaneda-Stoikov"),
              ("naive_matched", "Naive (same avg spread)"),
              ("naive_0.05", "Naive ($0.05, old baseline)")]
    labels = [g[1] for g in groups]
    n_paths = len(col("avellaneda_stoikov", "final_pnl"))

    fig, axes = plt.subplots(1, 3, figsize=(18, 5.5))
    panels = [
        ("final_pnl", "Terminal PnL ($)", "Terminal PnL across paths", "#c6dbef", "#1f77b4"),
        ("inv_std", r"Inventory std over time $\sigma_q$", "Inventory risk", "#fdd0a2", "#e6550d"),
        ("max_drawdown", "Max drawdown ($)", "Max drawdown per path", "#c7e9c0", "#2ca02c"),
    ]
    for ax, (name, ylabel, title, face, edge) in zip(axes, panels):
        data = [col(g[0], name) for g in groups]
        ax.boxplot(data, tick_labels=labels, patch_artist=True,
                   boxprops=dict(facecolor=face, color=edge),
                   medianprops=dict(color="black", linewidth=1.5))
        means = ", ".join(f"{np.mean(d):.2f}" for d in data)
        ax.set_ylabel(ylabel, fontsize=11, fontweight="bold")
        ax.set_title(f"{title}\n(means: {means})", fontsize=12, fontweight="bold")
        ax.tick_params(axis="x", labelsize=9)
        ax.grid(True, linestyle=":", alpha=0.6)

    fig.suptitle(f"Monte Carlo ensemble, {n_paths} paths, common random numbers", fontsize=13)
    plt.tight_layout()
    mc_out = os.path.join(out_dir, "monte_carlo_distributions.png")
    plt.savefig(mc_out, dpi=200)
    plt.close()
    print(f"Generated {mc_out}")


def plot_spread_sweep(csv_path="results/spread_sweep.csv", out_dir="results"):
    if not os.path.exists(csv_path):
        print(f"File not found: {csv_path}")
        return
    import csv
    with open(csv_path) as f:
        rows = list(csv.DictReader(f))
    asr = next(r for r in rows if r["strategy"] == "avellaneda_stoikov")
    naive = sorted((r for r in rows if r["strategy"].startswith("naive_") and r["strategy"] != "naive_matched"),
                   key=lambda r: float(r["mean_quoted_half_spread"]))
    h = np.array([float(r["mean_quoted_half_spread"]) for r in naive])
    pnl = np.array([float(r["pnl_mean"]) for r in naive])
    se = np.array([float(r["pnl_se"]) for r in naive])
    pnl_std = np.array([float(r["pnl_std"]) for r in naive])
    inv = np.array([float(r["inv_std_mean"]) for r in naive])
    as_h = float(asr["mean_quoted_half_spread"])

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(14, 5.5))
    ax1.errorbar(h, pnl, yerr=1.96 * se, fmt="o-", color="#d62728", capsize=3, label="Naive: mean PnL (95% CI)")
    ax1.fill_between(h, pnl - pnl_std, pnl + pnl_std, color="#d62728", alpha=0.12, label="Naive: +/- 1 std across paths")
    ax1.errorbar([as_h], [float(asr["pnl_mean"])], yerr=[1.96 * float(asr["pnl_se"])], fmt="s", color="#1f77b4",
                 markersize=9, capsize=3, label="Avellaneda-Stoikov")
    ax1.errorbar([as_h], [float(asr["pnl_mean"])], yerr=[float(asr["pnl_std"])], fmt="none", color="#1f77b4",
                 alpha=0.4, elinewidth=8)
    ax1.axvline(as_h, color="gray", linestyle=":")
    ax1.set_xlabel("Average quoted half-spread ($)", fontsize=12, fontweight="bold")
    ax1.set_ylabel("Terminal PnL ($)", fontsize=12, fontweight="bold")
    ax1.set_title("PnL vs spread: AS sits on the naive curve", fontsize=13, fontweight="bold")
    ax1.grid(True, linestyle=":", alpha=0.6)
    ax1.legend(fontsize=10, loc="lower right")

    ax2.plot(h, inv, "o-", color="#d62728", label="Naive fixed spread")
    ax2.plot([as_h], [float(asr["inv_std_mean"])], "s", color="#1f77b4", markersize=9, label="Avellaneda-Stoikov")
    ax2.axvline(as_h, color="gray", linestyle=":")
    ax2.set_xlabel("Average quoted half-spread ($)", fontsize=12, fontweight="bold")
    ax2.set_ylabel(r"Mean inventory std $\sigma_q$", fontsize=12, fontweight="bold")
    ax2.set_title("Inventory risk vs spread: where AS actually wins", fontsize=13, fontweight="bold")
    ax2.set_ylim(bottom=0)
    ax2.grid(True, linestyle=":", alpha=0.6)
    ax2.legend(fontsize=10)

    plt.tight_layout()
    out = os.path.join(out_dir, "spread_sweep.png")
    plt.savefig(out, dpi=200)
    plt.close()
    print(f"Generated {out}")


if __name__ == "__main__":
    plot_single_trajectory()
    plot_monte_carlo()
    plot_spread_sweep()

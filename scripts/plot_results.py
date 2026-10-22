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
    ax1.plot(time, naive_pnl, label="Naive Fixed-Spread Quoter", color="#d62728", linewidth=1.8, linestyle="--")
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
    ax1.plot(time, naive_inv, label="Naive Fixed-Spread", color="#d62728", alpha=0.75, linewidth=1.2, linestyle="--")
    ax1.axhline(0, color="black", linestyle=":", alpha=0.5)
    ax1.set_xlabel("Time Horizon $t / T$", fontsize=12, fontweight="bold")
    ax1.set_ylabel("Inventory Position $q_t$", fontsize=12, fontweight="bold")
    ax1.set_title("Inventory Trajectory Over Time", fontsize=13, fontweight="bold")
    ax1.grid(True, linestyle=":", alpha=0.6)
    ax1.legend(loc="upper right", fontsize=11)

    bins = np.linspace(min(np.min(as_inv), np.min(naive_inv)) - 2, max(np.max(as_inv), np.max(naive_inv)) + 2, 25)
    ax2.hist(as_inv, bins=bins, alpha=0.6, color="#1f77b4", label=rf"Avellaneda-Stoikov ($\sigma_q$={np.std(as_inv):.2f})", density=True)
    ax2.hist(naive_inv, bins=bins, alpha=0.5, color="#d62728", label=rf"Naive Fixed ($\sigma_q$={np.std(naive_inv):.2f})", density=True)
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

def plot_monte_carlo(csv_path="results/monte_carlo_results.csv", out_dir="results"):
    if not os.path.exists(csv_path):
        print(f"File not found: {csv_path}")
        return

    data = np.genfromtxt(csv_path, delimiter=",", names=True)
    as_pnl = data["as_pnl"]
    naive_pnl = data["naive_pnl"]
    as_sharpe = data["as_sharpe"]
    naive_sharpe = data["naive_sharpe"]
    as_inv_std = data["as_inv_std"]
    naive_inv_std = data["naive_inv_std"]

    fig, (ax1, ax2, ax3) = plt.subplots(1, 3, figsize=(18, 5))

    # PnL distribution
    ax1.boxplot([as_pnl, naive_pnl], tick_labels=["Avellaneda-Stoikov", "Naive Fixed"], patch_artist=True,
                boxprops=dict(facecolor="#c6dbef", color="#1f77b4"),
                medianprops=dict(color="black", linewidth=1.5))
    ax1.set_ylabel("Final PnL ($)", fontsize=11, fontweight="bold")
    ax1.set_title(f"Monte Carlo Final PnL\n(AS Mean: ${np.mean(as_pnl):.2f} vs Naive: ${np.mean(naive_pnl):.2f})", fontsize=12, fontweight="bold")
    ax1.grid(True, linestyle=":", alpha=0.6)

    # Sharpe distribution
    ax2.boxplot([as_sharpe, naive_sharpe], tick_labels=["Avellaneda-Stoikov", "Naive Fixed"], patch_artist=True,
                boxprops=dict(facecolor="#c7e9c0", color="#2ca02c"),
                medianprops=dict(color="black", linewidth=1.5))
    ax2.set_ylabel("Sharpe Ratio", fontsize=11, fontweight="bold")
    ax2.set_title(f"Monte Carlo Sharpe Ratio\n(AS Mean: {np.mean(as_sharpe):.2f} vs Naive: {np.mean(naive_sharpe):.2f})", fontsize=12, fontweight="bold")
    ax2.grid(True, linestyle=":", alpha=0.6)

    # Inventory Std Dev
    ax3.boxplot([as_inv_std, naive_inv_std], tick_labels=["Avellaneda-Stoikov", "Naive Fixed"], patch_artist=True,
                boxprops=dict(facecolor="#fdd0a2", color="#e6550d"),
                medianprops=dict(color="black", linewidth=1.5))
    ax3.set_ylabel(r"Inventory Std Dev $\sigma_q$", fontsize=11, fontweight="bold")
    ax3.set_title(f"Inventory Risk\n(AS: {np.mean(as_inv_std):.2f} vs Naive: {np.mean(naive_inv_std):.2f})", fontsize=12, fontweight="bold")
    ax3.grid(True, linestyle=":", alpha=0.6)

    plt.tight_layout()
    mc_out = os.path.join(out_dir, "monte_carlo_distributions.png")
    plt.savefig(mc_out, dpi=200)
    plt.close()
    print(f"Generated {mc_out}")

if __name__ == "__main__":
    plot_single_trajectory()
    plot_monte_carlo()

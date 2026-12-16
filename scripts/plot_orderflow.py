#!/usr/bin/env python3
"""Plots for the order-flow simulation (reads results/orderflow/*.csv)."""
import csv
import os

os.environ.setdefault("MPLCONFIGDIR", "/tmp/matplotlib_cache")
import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

DIR = "results/orderflow"
AS_COLOR = "#257de0"     # categorical slot 1
NAIVE_COLOR = "#f47230"  # categorical slot 2
TEXT = "#191919"
TEXT_2 = "#666666"
GRID = "#e6e6e6"

plt.rcParams.update({
    "axes.edgecolor": TEXT_2, "axes.labelcolor": TEXT, "xtick.color": TEXT_2, "ytick.color": TEXT_2,
    "axes.grid": True, "grid.color": GRID, "grid.linewidth": 0.8, "axes.spines.top": False,
    "axes.spines.right": False, "font.size": 10, "axes.titleweight": "bold", "axes.titlesize": 11,
    "legend.frameon": False,
})


def read(name):
    with open(os.path.join(DIR, name)) as f:
        return list(csv.DictReader(f))


def trajectory():
    rows = read("as_trajectory.csv")
    t = np.array([float(r["t"]) for r in rows])
    w = (t >= t[0] + 60) & (t <= t[0] + 120)  # one hour, well inside the session
    tt = t[w] - t[0]
    fair = np.array([float(r["fair"]) for r in rows])[w]
    mid = np.array([float(r["mid"]) for r in rows])[w]
    bid = np.array([float(r["mm_bid"]) for r in rows], dtype=float)[w]
    ask = np.array([float(r["mm_ask"]) for r in rows], dtype=float)[w]
    inv = np.array([int(r["inventory"]) for r in rows])[w]
    bid[bid == 0] = np.nan
    ask[ask == 0] = np.nan

    fig, (a1, a2) = plt.subplots(2, 1, figsize=(10, 6.5), sharex=True, gridspec_kw={"height_ratios": [2.2, 1]})
    a1.plot(tt, fair, color=TEXT, linewidth=2, label="Fair value V (hidden from the market maker)")
    a1.plot(tt, mid, color=TEXT_2, linewidth=1.2, linestyle="--", label="Book mid")
    a1.step(tt, bid, where="post", color=AS_COLOR, linewidth=1.4, label="AS resting bid")
    a1.step(tt, ask, where="post", color=AS_COLOR, linewidth=1.4, alpha=0.55, label="AS resting ask")
    a1.set_ylabel("Price (ticks)")
    a1.set_title("Avellaneda-Stoikov quoting inside the matching engine (one test path, one hour)", pad=30)
    a1.legend(loc="lower left", bbox_to_anchor=(0.0, 1.0), ncol=4, fontsize=9)
    a2.step(tt, inv, where="post", color=AS_COLOR, linewidth=2)
    a2.axhline(0, color=TEXT_2, linewidth=0.8)
    a2.set_ylabel("Inventory (lots)")
    a2.set_xlabel("Minutes into the session")
    fig.tight_layout()
    fig.savefig(os.path.join(DIR, "as_trajectory.png"), dpi=150)
    plt.close(fig)


def head_to_head():
    rows = read("test_paths.csv")
    pnl = {s: np.array([float(r["pnl_liquidated"]) for r in rows if r["strategy"] == s])
           for s in ("avellaneda_stoikov", "naive_matched")}
    inv = {s: np.array([float(r["inv_std"]) for r in rows if r["strategy"] == s]) for s in pnl}
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(11, 4.2))
    lo = min(v.min() for v in pnl.values())
    hi = max(v.max() for v in pnl.values())
    bins = np.linspace(lo, hi, 50)
    for s, c, lab in (("naive_matched", NAIVE_COLOR, "Naive, same spread"),
                      ("avellaneda_stoikov", AS_COLOR, "Avellaneda-Stoikov")):
        a1.hist(pnl[s], bins=bins, color=c, alpha=0.65, edgecolor="white", linewidth=0.5,
                label=f"{lab}: mean {pnl[s].mean():.1f}, std {pnl[s].std(ddof=1):.1f}")
    a1.axvline(0, color=TEXT_2, linewidth=0.8)
    a1.set_xlabel("PnL after liquidation (ticks x lots per session)")
    a1.set_ylabel("Test paths")
    a1.set_title("Terminal PnL across 500 test paths")
    a1.legend(fontsize=9, loc="upper left")
    bins = np.linspace(0, max(v.max() for v in inv.values()), 40)
    for s, c, lab in (("naive_matched", NAIVE_COLOR, "Naive, same spread"),
                      ("avellaneda_stoikov", AS_COLOR, "Avellaneda-Stoikov")):
        a2.hist(inv[s], bins=bins, color=c, alpha=0.65, edgecolor="white", linewidth=0.5, label=lab)
    a2.set_xlabel("Inventory std over the session (lots)")
    a2.set_title("Inventory risk")
    a2.legend(fontsize=9)
    fig.tight_layout()
    fig.savefig(os.path.join(DIR, "head_to_head.png"), dpi=150)
    plt.close(fig)


def sensitivity():
    rows = [r for r in read("sensitivity.csv") if not r["scenario"].startswith("AS gamma")]
    rows = rows[::-1]
    y = np.arange(len(rows))
    fig, ax = plt.subplots(figsize=(10, 6.5))
    h = 0.38
    for off, key, c, lab in ((h / 2, "as", AS_COLOR, "Avellaneda-Stoikov"), (-h / 2, "naive", NAIVE_COLOR, "Naive, same spread")):
        m = np.array([float(r[f"{key}_pnl_mean"]) for r in rows])
        se = np.array([float(r[f"{key}_pnl_se"]) for r in rows])
        ax.barh(y + off, m, height=h - 0.04, color=c, label=lab, xerr=1.96 * se,
                error_kw={"ecolor": TEXT_2, "elinewidth": 1, "capsize": 2})
    ax.axvline(0, color=TEXT, linewidth=0.9)
    ax.set_yticks(y)
    ax.set_yticklabels([r["scenario"] for r in rows])
    ax.set_xlabel("Mean PnL after liquidation (ticks x lots per session), 95% CI")
    ax.set_title("Sensitivity: one assumption changed at a time, strategy calibration frozen")
    ax.legend(loc="lower right", fontsize=9)
    ax.grid(axis="y", visible=False)
    fig.tight_layout()
    fig.savefig(os.path.join(DIR, "sensitivity.png"), dpi=150)
    plt.close(fig)


def intensity():
    rows = read("fill_intensity.csv")
    d = np.array([float(r["delta_ticks"]) for r in rows])
    lam = np.array([float(r["lambda_per_min"]) for r in rows])
    fit = np.array([float(r["fit_lambda"]) for r in rows])
    fig, ax = plt.subplots(figsize=(6.5, 4))
    ax.semilogy(d, lam, "o", color=AS_COLOR, markersize=7, label="Measured on calibration paths")
    ax.semilogy(d, fit, color=TEXT_2, linewidth=2, label="Fit  A exp(-k delta)")
    ax.set_xlabel("Quote distance from mid, delta (ticks)")
    ax.set_ylabel("Rate a print reaches it (per minute)")
    ax.set_title("AS fill-intensity calibration")
    ax.legend(fontsize=9)
    fig.tight_layout()
    fig.savefig(os.path.join(DIR, "fill_intensity.png"), dpi=150)
    plt.close(fig)


if __name__ == "__main__":
    trajectory()
    head_to_head()
    sensitivity()
    intensity()
    print(f"Plots written to {DIR}/")

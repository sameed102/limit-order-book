#!/usr/bin/env python3
"""Plot the CSVs written by lob_sim.

    python3 sim/plot.py [csv_dir] [--out png_dir]

Writes overview.png (metrics over time) and structure.png (depth profile, impact, spread, and the
autocorrelation of returns) next to the CSVs by default. Needs numpy and matplotlib.
"""
import argparse
import csv
import os

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

BLUE, ORANGE, GREY = "#2a6fdb", "#e8731a", "#8a8f98"


def load(path):
    return np.genfromtxt(path, delimiter=",", names=True, dtype=float, encoding=None)


def rolling(x, n):
    """Trailing mean that ignores NaNs."""
    out = np.full(len(x), np.nan)
    for i in range(len(x)):
        seg = x[max(0, i - n + 1): i + 1]
        seg = seg[~np.isnan(seg)]
        if len(seg):
            out[i] = seg.mean()
    return out


def acf(x, max_lag):
    x = x - x.mean()
    denom = (x * x).sum()
    return np.array([(x[:-k] * x[k:]).sum() / denom for k in range(1, max_lag + 1)])


def style(ax, title, ylabel, xlabel=None):
    ax.set_title(title, loc="left", fontsize=11, fontweight="bold")
    ax.set_ylabel(ylabel)
    if xlabel:
        ax.set_xlabel(xlabel)
    ax.grid(True, alpha=0.25)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)


def overview(ts, out):
    t = ts["time"]
    fig, axes = plt.subplots(3, 2, figsize=(13, 9), sharex=True)
    smooth = 10

    ax = axes[0, 0]
    ax.plot(t, ts["mid"], color=BLUE, lw=1)
    style(ax, "Mid-price", "ticks")

    ax = axes[0, 1]
    ax.plot(t, ts["spread"], color=GREY, lw=0.6, alpha=0.7, label="per window")
    ax.plot(t, rolling(ts["spread"], smooth), color=BLUE, lw=1.6, label=f"{smooth}-window mean")
    ax.legend(frameon=False, fontsize=8)
    style(ax, "Bid-ask spread", "ticks")

    ax = axes[1, 0]
    ax.plot(t, ts["bid_depth5"], color=BLUE, lw=1, label="bid, top 5 ticks")
    ax.plot(t, ts["ask_depth5"], color=ORANGE, lw=1, label="ask, top 5 ticks")
    ax.legend(frameon=False, fontsize=8)
    style(ax, "Book depth near the touch", "lots")

    ax = axes[1, 1]
    ax.plot(t, ts["limit_fill_rate"] * 100, color=GREY, lw=0.6, alpha=0.7)
    ax.plot(t, rolling(ts["limit_fill_rate"] * 100, smooth), color=BLUE, lw=1.6)
    style(ax, "Limit-order fill rate", "% of terminating orders that filled")

    ax = axes[2, 0]
    ax.plot(t, ts["order_to_trade"], color=GREY, lw=0.6, alpha=0.7)
    ax.plot(t, rolling(ts["order_to_trade"], smooth), color=BLUE, lw=1.6)
    style(ax, "Order-to-trade ratio", "messages per trade", "model time")

    ax = axes[2, 1]
    ax.plot(t, ts["mean_impact"], color=GREY, lw=0.6, alpha=0.7)
    ax.plot(t, rolling(ts["mean_impact"], smooth), color=BLUE, lw=1.6)
    style(ax, "Price impact of market orders", "mean mid move, ticks", "model time")

    fig.suptitle("Order book metrics over time (one point per window)", x=0.01, ha="left", fontsize=13)
    fig.tight_layout()
    fig.savefig(out, dpi=140)
    plt.close(fig)


def structure(ts, depth, impact, out):
    fig, axes = plt.subplots(2, 2, figsize=(13, 9))

    ax = axes[0, 0]
    ax.plot(depth["distance"], depth["bid_qty"], "o", color=BLUE, ms=4, label="simulated bid")
    ax.plot(depth["distance"], depth["ask_qty"], "o", color=ORANGE, ms=4, label="simulated ask")
    ax.plot(depth["distance"], depth["model_qty"], "-", color="black", lw=1.2, label=r"$\lambda(d)/\theta$ (no executions)")
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.legend(frameon=False, fontsize=8)
    style(ax, "Average depth by distance from mid", "lots", "ticks from mid")

    ax = axes[0, 1]
    sizes = np.arange(len(impact["label"]))
    ax.errorbar(sizes, impact["mean"], yerr=1.96 * impact["se"], fmt="o-", color=BLUE, capsize=3)
    ax.set_xticks(sizes)
    ax.set_xticklabels(impact["label"])
    style(ax, "Price impact vs market order size", "mean mid move, ticks (95% CI)", "order size, lots")

    ax = axes[1, 0]
    sp = ts["spread"][~np.isnan(ts["spread"])]
    bins = np.arange(0.5, sp.max() + 1.5, 1)
    ax.hist(sp, bins=bins, color=BLUE, alpha=0.85, density=True)
    style(ax, "Spread distribution (window snapshots)", "fraction of windows", "spread, ticks")

    ax = axes[1, 1]
    ret = np.diff(ts["mid"])
    lags = np.arange(1, 21)
    band = 1.96 / np.sqrt(len(ret))
    ax.axhspan(-band, band, color=GREY, alpha=0.25, label="95% band for no correlation")
    ax.plot(lags, acf(ret, 20), "o-", color=BLUE, label="returns")
    ax.plot(lags, acf(np.abs(ret), 20), "s-", color=ORANGE, label="absolute returns")
    ax.axhline(0, color="black", lw=0.6)
    ax.legend(frameon=False, fontsize=8)
    style(ax, "Autocorrelation of mid-price returns", "autocorrelation", "lag, windows")

    fig.suptitle("Model structure checks", x=0.01, ha="left", fontsize=13)
    fig.tight_layout()
    fig.savefig(out, dpi=140)
    plt.close(fig)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("csv_dir", nargs="?", default="sim/output")
    ap.add_argument("--out", default=None, help="directory for the PNGs (default: csv_dir)")
    args = ap.parse_args()
    out = args.out or args.csv_dir
    os.makedirs(out, exist_ok=True)

    ts = load(os.path.join(args.csv_dir, "timeseries.csv"))
    depth = load(os.path.join(args.csv_dir, "depth_profile.csv"))
    with open(os.path.join(args.csv_dir, "impact_by_size.csv")) as f:
        rows = list(csv.DictReader(f))
    impact = {
        "label": [r["size"] for r in rows],
        "mean": np.array([float(r["mean_impact_ticks"]) for r in rows]),
        "se": np.array([float(r["stderr"]) for r in rows]),
    }

    overview(ts, os.path.join(out, "overview.png"))
    structure(ts, depth, impact, os.path.join(out, "structure.png"))

    ret = np.diff(ts["mid"])
    print(f"wrote {out}/overview.png and {out}/structure.png")
    print(f"return autocorrelation lag 1-3:           {np.round(acf(ret, 3), 3)}")
    print(f"absolute-return autocorrelation lag 1-3:  {np.round(acf(np.abs(ret), 3), 3)}")
    print(f"95% band for no correlation: +/-{1.96 / np.sqrt(len(ret)):.3f} (n={len(ret)})")


if __name__ == "__main__":
    main()

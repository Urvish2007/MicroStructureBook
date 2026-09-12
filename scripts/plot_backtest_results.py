#!/usr/bin/env python3
"""
Plots hit-rate/equity-curve charts from a CSV produced by
lb::backtest::BacktestHarness::write_csv() (columns: timestamp_ns,
signal_value, reference_price, forward_return).

Usage:
    python3 plot_backtest_results.py [path/to/ofi_backtest.csv] [--out out.png] [--title "OFI"]

Requires matplotlib (optional dependency -- only needed to run this
script, not to build or run the C++ project itself).
"""
import argparse
import csv
import sys


def load_samples(path):
    rows = []
    with open(path, newline="") as f:
        reader = csv.DictReader(f)
        for row in reader:
            rows.append((
                int(row["timestamp_ns"]),
                float(row["signal_value"]),
                float(row["reference_price"]),
                float(row["forward_return"]),
            ))
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv_path", nargs="?", default="ofi_backtest.csv")
    parser.add_argument("--out", default="backtest_results.png")
    parser.add_argument("--title", default=None, help="Signal name for the chart title")
    args = parser.parse_args()

    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("matplotlib is required to run this script: pip install matplotlib", file=sys.stderr)
        sys.exit(1)

    rows = load_samples(args.csv_path)
    if not rows:
        print(f"No data found in {args.csv_path}", file=sys.stderr)
        sys.exit(1)

    title = args.title or args.csv_path

    # Naive PnL equity curve: sign(signal) * forward_return, cumulative.
    equity = []
    running = 0.0
    for _, signal, _, forward_return in rows:
        direction = 1.0 if signal > 0 else (-1.0 if signal < 0 else 0.0)
        running += direction * forward_return
        equity.append(running)

    signals = [r[1] for r in rows]
    forward_returns = [r[3] for r in rows]

    fig, (ax_equity, ax_scatter) = plt.subplots(1, 2, figsize=(13, 5))

    ax_equity.plot(equity, linewidth=1)
    ax_equity.axhline(0, color="grey", linewidth=0.5)
    ax_equity.set_title(f"{title}: naive PnL equity curve")
    ax_equity.set_xlabel("Sample index")
    ax_equity.set_ylabel("Cumulative PnL (price ticks)")

    ax_scatter.scatter(signals, forward_returns, s=4, alpha=0.3)
    ax_scatter.axhline(0, color="grey", linewidth=0.5)
    ax_scatter.axvline(0, color="grey", linewidth=0.5)
    ax_scatter.set_title(f"{title}: signal vs forward return")
    ax_scatter.set_xlabel("Signal value")
    ax_scatter.set_ylabel("Forward return (price ticks)")

    fig.tight_layout()
    fig.savefig(args.out, dpi=150)
    print(f"Wrote {args.out} ({len(rows)} samples, final cumulative PnL={equity[-1]:.1f} ticks)")


if __name__ == "__main__":
    main()

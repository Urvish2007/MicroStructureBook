#!/usr/bin/env python3
"""
Plots a log-scale latency histogram from a CSV produced by
lb::latency::LatencyHistogram::write_csv() (columns: bucket_lower_bound_ns,count).

Usage:
    python3 plot_latency_histogram.py [path/to/tick_to_trade_latency_histogram.csv] [--out out.png]

Requires matplotlib (optional dependency -- only needed to run this script,
not to build or run the C++ project itself).
"""
import argparse
import csv
import sys


def load_histogram(path):
    buckets = []
    with open(path, newline="") as f:
        reader = csv.DictReader(f)
        for row in reader:
            buckets.append((int(row["bucket_lower_bound_ns"]), int(row["count"])))
    buckets.sort(key=lambda b: b[0])
    return buckets


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv_path", nargs="?", default="tick_to_trade_latency_histogram.csv")
    parser.add_argument("--out", default="latency_histogram.png")
    args = parser.parse_args()

    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("matplotlib is required to run this script: pip install matplotlib", file=sys.stderr)
        sys.exit(1)

    buckets = load_histogram(args.csv_path)
    if not buckets:
        print(f"No data found in {args.csv_path}", file=sys.stderr)
        sys.exit(1)

    ns_values = [b[0] for b in buckets]
    counts = [b[1] for b in buckets]
    total = sum(counts)

    # Percentile markers, computed the same way LatencyHistogram::percentile()
    # does (walking the sorted buckets and accumulating counts).
    def percentile(p):
        target = total * (p / 100.0)
        running = 0
        for ns, c in buckets:
            running += c
            if running >= target:
                return ns
        return ns_values[-1]

    p50, p99, p999 = percentile(50), percentile(99), percentile(99.9)

    fig, ax = plt.subplots(figsize=(10, 6))
    ax.bar(ns_values, counts, width=[max(1, ns * 0.3) for ns in ns_values], align="edge")
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_xlabel("Latency (ns, log scale)")
    ax.set_ylabel("Count (log scale)")
    ax.set_title(f"Tick-to-trade latency histogram (n={total})")

    for ns, label, color in [(p50, "p50", "green"), (p99, "p99", "orange"), (p999, "p99.9", "red")]:
        ax.axvline(ns, color=color, linestyle="--", linewidth=1)
        ax.text(ns, ax.get_ylim()[0] * 1.5, f" {label}={ns}ns", color=color, rotation=90, va="bottom")

    fig.tight_layout()
    fig.savefig(args.out, dpi=150)
    print(f"Wrote {args.out} (p50={p50}ns, p99={p99}ns, p99.9={p999}ns, n={total})")


if __name__ == "__main__":
    main()

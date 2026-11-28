#!/usr/bin/env python3
"""Plots and tables from saved runs in results/ (never from hand-written numbers).

    plot_results.py timeline --runs DIR... --label engine.version --metrics p999,recall --out F.png
    plot_results.py sweep    --runs DIR... --x engine.workers --metrics backlog_max,p999,recall_mean --out F.png
    plot_results.py static   --run DIR --out F.png
    plot_results.py readme   [--readme README.md]      # regenerate README results tables

A DIR may be results/<name> (the latest timestamped run inside is used) or a
specific results/<name>/<timestamp>. Every PNG is written with a CSV of the
plotted values next to it (the table view).

Colors: fixed categorical order (validated: blue, orange, aqua, yellow), bound
to the entity, never to its position in a given chart. Line styles are a
second encoding, and every series is direct-labeled at its last point.
"""
import argparse
import fnmatch
import glob
import json
import os
import re
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

SLOTS = ["#2a78d6", "#eb6834", "#1baf7a", "#eda100"]  # validated light-mode slots 1-4
STYLES = ["-", "--", "-.", ":"]
TEXT, TEXT2, GRID, AXIS = "#0b0b0b", "#52514e", "#e1e0d9", "#c3c2b7"
# Entity -> slot. Versions, triggers and policies always get the same color.
FIXED = {
    "background": 0, "inline": 1, "lazy_only": 2, "rebuild": 3,
    "every_delete": 0, "indegree": 1, "backlog": 2,
    "routed": 0, "cheap_only": 1, "careful_only": 2,
}

SEARCH_DT = np.dtype([("t", "<u8"), ("resp", "<u8"), ("serv", "<u8"), ("round", "<u4"), ("thread", "<u2"), ("tomb", "<u2")])
UPDATE_DT = np.dtype([("t", "<u8"), ("serv", "<u8"), ("lag", "<u8"), ("round", "<u4"), ("type", "<u4")])


def resolve(d):
    d = os.path.abspath(d)
    if os.path.exists(os.path.join(d, "summary.json")) or os.path.exists(os.path.join(d, "sweep.csv")):
        return d
    subs = sorted(s for s in glob.glob(os.path.join(d, "*")) if os.path.isdir(s) and re.search(r"\d{8}T\d{6}Z$", s))
    if not subs:
        sys.exit("no runs under %s" % d)
    return subs[-1]


class Run:
    def __init__(self, d):
        self.dir = resolve(d)
        self.config = json.load(open(os.path.join(self.dir, "config.json")))
        self.meta = json.load(open(os.path.join(self.dir, "meta.json")))
        p = os.path.join(self.dir, "summary.json")
        self.summary = json.load(open(p)) if os.path.exists(p) else {}
        p = os.path.join(self.dir, "rounds.csv")
        self.rounds = pd.read_csv(p) if os.path.exists(p) else None
        self._search = None

    def get(self, dotted):
        v = self.config
        for k in dotted.split("."):
            v = v[k]
        return v

    @property
    def search(self):
        if self._search is None:
            self._search = np.fromfile(os.path.join(self.dir, "raw", "search.bin"), dtype=SEARCH_DT)
        return self._search

    def p999_timeline(self, window_s):
        s = self.search
        t = s["t"] / 1e9
        bins = np.floor(t / window_s).astype(int)
        rows = []
        for b in np.unique(bins):
            lat = s["resp"][bins == b] / 1e3
            if len(lat) >= 100:  # too few samples make P99.9 meaningless
                rows.append(((b + 0.5) * window_s, np.percentile(lat, 99.9), np.percentile(lat, 50), len(lat)))
        return pd.DataFrame(rows, columns=["t_s", "p999_us", "p50_us", "n"])


def style_axes(ax, xlabel, ylabel, title):
    # The panel title names the measure, so the y axis carries no duplicate label.
    ax.set_title(title, loc="left", fontsize=11, color=TEXT)
    ax.set_xlabel(xlabel, color=TEXT2)
    ax.grid(True, color=GRID, linewidth=0.6)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        ax.spines[side].set_color(AXIS)
    ax.tick_params(colors=TEXT2, labelsize=9)


def colors_for(labels):
    used, out = set(), {}
    for lab in labels:
        if lab in FIXED and FIXED[lab] not in used:
            out[lab] = FIXED[lab]
            used.add(FIXED[lab])
    free = [i for i in range(len(SLOTS)) if i not in used]
    for lab in labels:
        if lab not in out:
            if not free:
                sys.exit("more than %d series; facet instead" % len(SLOTS))
            out[lab] = free.pop(0)
    return out


def direct_label(ax, x, y, text, color):
    if len(x):
        ax.plot([x[-1]], [y[-1]], "o", color=color, markersize=4)
        ax._bgr_labels = getattr(ax, "_bgr_labels", []) + [(x[-1], y[-1], text)]


def place_labels(ax, min_gap_pt=10):
    """Direct labels at line ends, nudged apart vertically so they never overlap."""
    items = getattr(ax, "_bgr_labels", [])
    if not items:
        return
    fig = ax.figure
    fig.canvas.draw()
    to_disp = ax.transData.transform
    pts = sorted(((to_disp((x, y))[1], x, y, t) for x, y, t in items), key=lambda r: r[0])
    gap = min_gap_pt * fig.dpi / 72.0
    placed = []
    for yd, x, y, t in pts:
        if placed and yd - placed[-1] < gap:
            yd = placed[-1] + gap
        placed.append(yd)
        orig = to_disp((x, y))[1]
        ax.annotate(t, (x, y), xytext=(6, (yd - orig) * 72.0 / fig.dpi), textcoords="offset points",
                    va="center", fontsize=8, color=TEXT2, annotation_clip=False)


METRICS = {
    "p999": ("P99.9 search latency (µs)", "time (s)"),
    "p50": ("P50 search latency (µs)", "time (s)"),
    "recall": ("10-recall@10", "round"),
    "backlog": ("repair backlog (nodes)", "round"),
    "unreachable": ("unreachable live nodes", "round"),
    "antihubs": ("antihubs (live in-degree ≤ R/8)", "round"),
}


def timeline(args):
    runs = [Run(d) for d in args.runs]
    labels = args.labels if args.labels else [str(r.get(args.label)) for r in runs]
    cmap = colors_for(labels)
    metrics = args.metrics.split(",")
    fig, axes = plt.subplots(1, len(metrics), figsize=(5.2 * len(metrics), 3.8), squeeze=False)
    table = []
    for ax, m in zip(axes[0], metrics):
        ylabel, xlabel = METRICS[m]
        for run, lab in zip(runs, labels):
            slot = cmap[lab]
            if m in ("p999", "p50"):
                df = run.p999_timeline(args.window)
                x, y = df["t_s"].values, df["%s_us" % m].values
            else:
                col = {"recall": "recall", "backlog": "backlog", "unreachable": "unreachable_live",
                       "antihubs": "antihubs"}[m]
                x, y = run.rounds["round"].values, run.rounds[col].values
            # Dashed/dotted series draw above solid ones so exact overlaps stay visible.
            ax.plot(x, y, STYLES[slot], color=SLOTS[slot], linewidth=2, label=lab, zorder=2 + slot)
            direct_label(ax, x, y, lab, SLOTS[slot])
            table += [{"series": lab, "metric": m, "x": xi, "y": yi, "run": run.dir} for xi, yi in zip(x, y)]
        style_axes(ax, xlabel, ylabel, ylabel)
        if m in ("p999", "p50") and args.log:
            ax.set_yscale("log")
        ax.margins(x=0.22)
    axes[0][0].legend(frameon=False, fontsize=8, loc="best")
    if args.title:
        fig.suptitle(args.title, x=0.01, ha="left", fontsize=12, color=TEXT)
    finish(fig, args.out, table, runs)


def sweep(args):
    runs = sorted((Run(d) for d in args.runs), key=lambda r: r.get(args.x))
    xs = [r.get(args.x) for r in runs]
    metrics = args.metrics.split(",")
    fig, axes = plt.subplots(1, len(metrics), figsize=(4.6 * len(metrics), 3.6), squeeze=False)
    table = []
    names = {"backlog_max": "max repair backlog (nodes)", "backlog_end": "backlog at end of run (nodes)",
             "p999": "P99.9 search latency (µs)", "recall_mean": "mean 10-recall@10",
             "delete_p99": "P99 delete latency (µs)", "drain_s": "time to drain backlog (s)"}
    for ax, m in zip(axes[0], metrics):
        ys = []
        for r in runs:
            ys.append({"backlog_max": lambda: r.rounds["backlog"].max(),
                       "backlog_end": lambda: r.summary["backlog_at_end"],
                       "p999": lambda: r.summary["search_response_us"]["p999"],
                       "recall_mean": lambda: r.summary["recall_mean"],
                       "delete_p99": lambda: r.summary["delete_us"]["p99"],
                       "drain_s": lambda: r.summary["drain_seconds"]}[m]())
        ax.plot(xs, ys, "-o", color=SLOTS[0], linewidth=2, markersize=8)
        style_axes(ax, args.x.split(".")[-1], names[m], names[m])
        table += [{"metric": m, "x": x, "y": y, "run": r.dir} for x, y, r in zip(xs, ys, runs)]
    if args.title:
        fig.suptitle(args.title, x=0.01, ha="left", fontsize=12, color=TEXT)
    finish(fig, args.out, table, runs)


def static(args):
    d = resolve(args.run)
    df = pd.read_csv(os.path.join(d, "sweep.csv"))
    qcol = "qps_1thread"
    fig, ax = plt.subplots(figsize=(5.2, 3.8))
    ax.plot(df["recall_at_10"], df[qcol], "-o", color=SLOTS[0], linewidth=2, markersize=6)
    for _, row in df.iterrows():
        if row["L_s"] in (10, 50, 100, 200):
            ax.annotate("L=%d" % row["L_s"], (row["recall_at_10"], row[qcol]), xytext=(4, 4),
                        textcoords="offset points", fontsize=8, color=TEXT2)
    style_axes(ax, "10-recall@10", "queries per second (1 thread)", "Static index: recall vs QPS")
    ax.set_yscale("log")
    cfg = json.load(open(os.path.join(d, "config.json")))
    fig.text(0.01, 0.005, "R=%(R)s L_build=%(L_build)s α=%(alpha).2f n=%(n)s" % cfg["index"], fontsize=7, color=TEXT2)
    fig.tight_layout()
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    fig.savefig(args.out, dpi=150)
    df.to_csv(os.path.splitext(args.out)[0] + ".csv", index=False)
    print("wrote", args.out)


def finish(fig, out, table, runs):
    machines = sorted({r.meta["machine"]["cpu"] for r in runs})
    commits = sorted({r.meta["git_commit"][:8] + ("+dirty" if r.meta.get("git_dirty") else "") for r in runs})
    fig.text(0.01, 0.005, "machine: %s · commit: %s" % (", ".join(machines), ", ".join(commits)), fontsize=7, color=TEXT2)
    fig.tight_layout(rect=(0, 0.03, 1, 0.95))
    for ax in fig.axes:
        place_labels(ax)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    fig.savefig(out, dpi=150)
    pd.DataFrame(table).to_csv(os.path.splitext(out)[0] + ".csv", index=False)
    print("wrote", out)


# ---- README tables -----------------------------------------------------------------

def fmt(v, digits=1):
    return "TBD" if v is None else ("%.*f" % (digits, v))


def achieved_update_rate(run):
    """Update ops per second of update-phase time: round ops / (round span - round-end probe)."""
    if run.rounds is None:
        return None
    r = run.rounds[run.rounds["ops"] > 0]
    t = (r["t_end_s"] - r["t_start_s"] - r["probe_seconds"]).sum()
    return r["ops"].sum() / t if t > 0 else None


def readme(args):
    path = args.readme
    text = open(path).read()
    start, end = "<!-- results:start -->", "<!-- results:end -->"
    if start not in text:
        sys.exit("README has no results markers")
    lines = []
    for title, pattern in [("Smoke runs (SIFT100K, development laptop)", "smoke_*"),
                           ("Full-size runs on the development Mac (shortened, ADR-016)", "full_*_mac_*"),
                           ("Full runs (Linux)", "full_*")]:
        dirs = sorted(d for d in glob.glob(os.path.join(ROOT, "results", pattern)) if os.path.isdir(d))
        if pattern == "full_*":  # the Mac runs have their own section
            dirs = [d for d in dirs if not fnmatch.fnmatch(os.path.basename(d), "full_*_mac_*")]
        dirs = [d for d in dirs if "_calib_" not in os.path.basename(d)]  # short rate checks, not results
        lines.append("### %s\n" % title)
        runs = []
        for d in dirs:
            try:
                runs.append(Run(d))
            except (SystemExit, FileNotFoundError):
                pass
        runs = [r for r in runs if r.summary]
        if not runs:
            lines.append("TBD: no saved runs yet.\n")
            continue
        lines.append("| run | version | trigger | policy | workers | P50 search (µs) | P99.9 search (µs) | "
                     "P99 delete (µs) | mean recall | min recall | backlog at end | updates/s achieved / configured | machine |")
        lines.append("|---|---|---|---|---|---|---|---|---|---|---|---|---|")
        for r in runs:
            s, e = r.summary, r.config["engine"]
            lines.append("| `%s` | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s / %s | %s |" % (
                os.path.relpath(r.dir, ROOT), e["version"], e["trigger"], e["policy"],
                e["workers"] if e["version"] == "background" else "-",
                fmt(s["search_response_us"]["p50"]), fmt(s["search_response_us"]["p999"]),
                fmt(s["delete_us"]["p99"]), fmt(s["recall_mean"], 4), fmt(s["recall_min"], 4),
                s["backlog_at_end"], fmt(achieved_update_rate(r), 0), fmt(r.config["load"]["update_ops_per_sec"], 0),
                r.meta["machine"]["cpu"]))
        lines.append("")
    static_dirs = sorted(glob.glob(os.path.join(ROOT, "results", "static_*")))
    lines.append("### Static index (Phase 1 check)\n")
    if not static_dirs:
        lines.append("TBD: no saved runs yet.\n")
    for d in static_dirs:
        rd = resolve(d)
        df = pd.read_csv(os.path.join(rd, "sweep.csv"))
        cfg = json.load(open(os.path.join(rd, "config.json")))
        meta = json.load(open(os.path.join(rd, "meta.json")))
        lines.append("`%s` (n=%s, R=%s, L_build=%s, α=%.2f; %s)\n" % (
            os.path.relpath(rd, ROOT), cfg["index"]["n"], cfg["index"]["R"], cfg["index"]["L_build"],
            cfg["index"]["alpha"], meta["machine"]["cpu"]))
        lines.append("| L_s | 10-recall@10 | QPS, 1 thread | QPS, %s threads |" % cfg["threads"])
        lines.append("|---|---|---|---|")
        mt = [c for c in df.columns if c.startswith("qps_") and c != "qps_1thread"][0]
        for _, row in df.iterrows():
            lines.append("| %d | %.4f | %.0f | %.0f |" % (row["L_s"], row["recall_at_10"], row["qps_1thread"], row[mt]))
        lines.append("")
    new = text.split(start)[0] + start + "\n\n" + "\n".join(lines) + "\n" + end + text.split(end)[1]
    open(path, "w").write(new)
    print("updated", path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    t = sub.add_parser("timeline")
    t.add_argument("--runs", nargs="+", required=True)
    t.add_argument("--label", default="engine.version", help="config key that names each series")
    t.add_argument("--labels", nargs="+", help="explicit series names, one per run")
    t.add_argument("--metrics", default="p999,recall")
    t.add_argument("--window", type=float, default=1.0, help="seconds per latency window")
    t.add_argument("--log", action="store_true", help="log scale for latency")
    t.add_argument("--title", default="")
    t.add_argument("--out", required=True)
    s = sub.add_parser("sweep")
    s.add_argument("--runs", nargs="+", required=True)
    s.add_argument("--x", required=True)
    s.add_argument("--metrics", default="backlog_max,p999,recall_mean")
    s.add_argument("--title", default="")
    s.add_argument("--out", required=True)
    st = sub.add_parser("static")
    st.add_argument("--run", required=True)
    st.add_argument("--out", required=True)
    r = sub.add_parser("readme")
    r.add_argument("--readme", default=os.path.join(ROOT, "README.md"))
    a = ap.parse_args()
    {"timeline": timeline, "sweep": sweep, "static": static, "readme": readme}[a.cmd](a)


if __name__ == "__main__":
    main()

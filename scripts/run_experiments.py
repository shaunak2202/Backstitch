#!/usr/bin/env python3
"""Run experiments: profile + experiment -> one bgr_run per entry, then plots.

    python3 -I scripts/run_experiments.py --profile configs/profiles/smoke_sift100k.json \
        --experiment configs/experiments/rq1_main.json [--plots-dir plots/smoke] [--only inline,background]
        [--plots-only]

Each run's config is profile ⊕ experiment.base ⊕ run.override (JSON merge
patch, later wins), named <profile>_<experiment>_<run>, and results go to
results/<that name>/<timestamp>/. "load_scale" in experiment.base multiplies
profile load values (e.g. RQ4 runs updates at 4x the profile rate).

Python only orchestrates: every timed operation runs inside the C++ bgr_run.
"""
import argparse
import copy
import json
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))


def merge(a, b):
    """RFC 7386 merge patch."""
    if not isinstance(b, dict):
        return copy.deepcopy(b)
    out = copy.deepcopy(a) if isinstance(a, dict) else {}
    for k, v in b.items():
        if v is None:
            out.pop(k, None)
        else:
            out[k] = merge(out.get(k), v)
    return out


def load(path):
    with open(path) as f:
        return json.load(f)


def stem(path):
    return os.path.splitext(os.path.basename(path))[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--profile", required=True)
    ap.add_argument("--experiment", required=True)
    ap.add_argument("--plots-dir", default=None)
    ap.add_argument("--only", default="")
    ap.add_argument("--plots-only", action="store_true")
    ap.add_argument("--bin", default=os.path.join(ROOT, "build", "bgr_run"))
    args = ap.parse_args()

    profile, exp = load(args.profile), load(args.experiment)
    prefix = "%s_%s" % (stem(args.profile), stem(args.experiment))
    base = merge(profile, {k: v for k, v in exp.get("base", {}).items() if k != "load_scale"})
    for key, factor in exp.get("base", {}).get("load_scale", {}).items():
        base["load"][key] = base["load"][key] * factor
    base.pop("_comment", None)
    only = set(filter(None, args.only.split(",")))
    cfg_dir = os.path.join(ROOT, "build", "configs")
    os.makedirs(cfg_dir, exist_ok=True)

    failed = []
    for run in exp["runs"]:
        if only and run["name"] not in only:
            continue
        name = "%s_%s" % (prefix, run["name"])
        if args.plots_only:
            continue
        cfg = merge(base, run.get("override", {}))
        cfg["name"] = name
        path = os.path.join(cfg_dir, name + ".json")
        with open(path, "w") as f:
            json.dump(cfg, f, indent=2)
        print("=== %s" % name, flush=True)
        if subprocess.call([args.bin, "--config", path], cwd=ROOT) != 0:
            failed.append(name)

    plots_dir = args.plots_dir or os.path.join(ROOT, "plots", stem(args.profile))
    for p in exp.get("plots", []):
        dirs = [os.path.join(ROOT, "results", "%s_%s" % (prefix, r)) for r in p["runs"]]
        if not all(os.path.isdir(d) for d in dirs):
            print("skipping plot %s: missing runs" % p["out"])
            continue
        cmd = [sys.executable, "-I", os.path.join(ROOT, "scripts", "plot_results.py"), p["kind"], "--runs"] + dirs
        cmd += ["--out", os.path.join(plots_dir, p["out"]), "--title", p.get("title", "") + " (%s)" % stem(args.profile)]
        if p["kind"] == "timeline":
            cmd += ["--metrics", p["metrics"]]
            if p.get("label", "engine.version") == "name":
                cmd += ["--labels"] + p["runs"]
            else:
                cmd += ["--label", p.get("label", "engine.version")]
        else:
            cmd += ["--x", p["x"], "--metrics", p["metrics"]]
        subprocess.call(cmd, cwd=ROOT)
    if failed:
        sys.exit("failed runs: %s" % ", ".join(failed))


if __name__ == "__main__":
    main()

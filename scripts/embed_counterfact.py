#!/usr/bin/env python3
"""Embed the CounterFact dataset for the paired-variant replacement workload.

Downloads CounterFact from HuggingFace, constructs full sentences from the
template/subject/target fields, embeds them with all-MiniLM-L6-v2
(384 dims, L2-normalized), and writes:

  data/counterfact/base.fbin         -- 15 000 base-fact vectors (128-d float32)
  data/counterfact/variants.fbin     -- ~35 000 variant vectors  (128-d float32)
  data/counterfact/queries.fvecs     -- 1 000 query vectors      (128-d float32)
  data/counterfact/variant_map.json  -- {base_row: [variant_row, ...]}
  data/counterfact/meta.json         -- provenance

Deterministic: seed controls fact sampling and paraphrase selection.
"""

from __future__ import annotations

import argparse
import json
import os
import struct
import sys
from pathlib import Path

import numpy as np


def write_fbin(path: str, vecs: np.ndarray) -> None:
    """Write float32 matrix as .fbin (uint32 n, uint32 dim, then row-major floats)."""
    n, d = vecs.shape
    with open(path, "wb") as f:
        f.write(struct.pack("<II", n, d))
        vecs.astype(np.float32).tofile(f)


def write_fvecs(path: str, vecs: np.ndarray) -> None:
    """Write float32 matrix as .fvecs (per-row: uint32 dim, then dim floats)."""
    n, d = vecs.shape
    out = np.empty((n, 1 + d), dtype=np.float32)
    out[:, 0] = np.float32(d)           # reinterpret as float for the 4-byte dim field
    out[:, 0] = out[:, 0].view(np.float32)
    out[:, 1:] = vecs
    # The dim prefix must be a little-endian uint32, written as 4 raw bytes.
    with open(path, "wb") as f:
        for i in range(n):
            f.write(struct.pack("<I", d))
            vecs[i].astype(np.float32).tofile(f)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out", default="data/counterfact", help="output directory")
    ap.add_argument("--dim", type=int, default=0,
                    help="truncate to this many dims (0 = use model native dim)")
    ap.add_argument("--base-facts", type=int, default=15000,
                    help="number of facts for the base set")
    ap.add_argument("--max-paraphrases", type=int, default=1,
                    help="max paraphrases per fact to include as variants")
    ap.add_argument("--n-queries", type=int, default=1000,
                    help="number of query vectors to hold out")
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--model", default="sentence-transformers/all-MiniLM-L6-v2",
                    help="sentence-transformers model name")
    ap.add_argument("--batch-size", type=int, default=256,
                    help="embedding batch size")
    args = ap.parse_args()

    rng = np.random.default_rng(args.seed)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    # ---- 1. Load CounterFact ------------------------------------------------
    print("Loading CounterFact from HuggingFace...", flush=True)
    from datasets import load_dataset
    ds = load_dataset("azhx/counterfact", split="train+test")
    print(f"  {len(ds)} rows loaded.")

    # Sort by case_id for determinism, then shuffle with seed.
    indices = list(range(len(ds)))
    case_ids = [ds[i]["case_id"] for i in indices]
    indices.sort(key=lambda i: case_ids[i])
    rng.shuffle(indices)

    # ---- 2. Construct sentences ---------------------------------------------
    # Split: first base_facts for base+variants, next n_queries for queries,
    # rest unused.
    n_base = min(args.base_facts, len(indices) - args.n_queries)
    base_indices = indices[:n_base]
    query_indices = indices[n_base : n_base + args.n_queries]

    base_sentences: list[str] = []        # one per base fact
    variant_sentences: list[str] = []     # counterfactuals + paraphrases
    variant_map: dict[int, list[int]] = {}  # base_row -> [variant_row, ...]

    for row_idx, ds_idx in enumerate(base_indices):
        row = ds[ds_idx]
        rw = row["requested_rewrite"]
        template = rw["prompt"]
        subject = rw["subject"]
        true_target = rw["target_true"]["str"]
        cf_target = rw["target_new"]["str"]

        # True sentence: fill template + append target
        true_sent = template.replace("{}", subject) + " " + true_target
        base_sentences.append(true_sent)

        variants_for_this: list[int] = []

        # Counterfactual (value-changed edit)
        cf_sent = template.replace("{}", subject) + " " + cf_target
        variants_for_this.append(len(variant_sentences))
        variant_sentences.append(cf_sent)

        # Paraphrases from generation_prompts (restated edits)
        gen_prompts = row.get("generation_prompts", []) or []
        n_para = min(args.max_paraphrases, len(gen_prompts))
        if n_para > 0:
            chosen = rng.choice(len(gen_prompts), size=n_para, replace=False)
            for pi in chosen:
                para_sent = gen_prompts[pi] + " " + true_target
                variants_for_this.append(len(variant_sentences))
                variant_sentences.append(para_sent)

        variant_map[row_idx] = variants_for_this

    # Query sentences: true facts from the held-out set
    query_sentences: list[str] = []
    for ds_idx in query_indices:
        row = ds[ds_idx]
        rw = row["requested_rewrite"]
        true_sent = rw["prompt"].replace("{}", rw["subject"]) + " " + rw["target_true"]["str"]
        query_sentences.append(true_sent)

    print(f"  Base facts:  {len(base_sentences)}")
    print(f"  Variants:    {len(variant_sentences)}")
    print(f"  Queries:     {len(query_sentences)}")

    # ---- 3. Embed -----------------------------------------------------------
    print(f"Loading model {args.model}...", flush=True)
    from sentence_transformers import SentenceTransformer

    model = SentenceTransformer(args.model)

    all_sentences = base_sentences + variant_sentences + query_sentences
    native_dim = model.get_sentence_embedding_dimension()
    trunc_dim = args.dim if args.dim > 0 else native_dim
    print(f"Embedding {len(all_sentences)} sentences (native {native_dim}d"
          f"{', truncated to ' + str(trunc_dim) + 'd' if trunc_dim < native_dim else ''})...",
          flush=True)

    embeddings = model.encode(
        all_sentences,
        batch_size=args.batch_size,
        show_progress_bar=True,
        normalize_embeddings=True,
    )

    # Optional truncation (for Matryoshka-trained models)
    if trunc_dim < native_dim:
        embeddings = embeddings[:, :trunc_dim].copy()
        norms = np.linalg.norm(embeddings, axis=1, keepdims=True)
        norms[norms == 0] = 1.0
        embeddings = (embeddings / norms).astype(np.float32)
    else:
        embeddings = embeddings.astype(np.float32)

    n_b = len(base_sentences)
    n_v = len(variant_sentences)
    n_q = len(query_sentences)

    base_vecs = embeddings[:n_b]
    variant_vecs = embeddings[n_b : n_b + n_v]
    query_vecs = embeddings[n_b + n_v :]

    # ---- 4. Write files -----------------------------------------------------
    print("Writing output files...", flush=True)

    write_fbin(str(out / "base.fbin"), base_vecs)
    write_fbin(str(out / "variants.fbin"), variant_vecs)
    write_fvecs(str(out / "queries.fvecs"), query_vecs)

    with open(out / "variant_map.json", "w") as f:
        json.dump(variant_map, f, separators=(",", ":"))

    actual_dim = embeddings.shape[1]
    meta = {
        "model": args.model,
        "dim": actual_dim,
        "native_dim": native_dim,
        "truncated": trunc_dim < native_dim,
        "source": "azhx/counterfact (HuggingFace)",
        "seed": args.seed,
        "base_facts": n_b,
        "variants": n_v,
        "queries": n_q,
        "max_paraphrases": args.max_paraphrases,
        "variants_per_base": {
            "min": min(len(v) for v in variant_map.values()),
            "max": max(len(v) for v in variant_map.values()),
            "mean": round(sum(len(v) for v in variant_map.values()) / len(variant_map), 2),
        },
    }
    with open(out / "meta.json", "w") as f:
        json.dump(meta, f, indent=2)

    # Summary
    base_mb = n_b * actual_dim * 4 / 1e6
    var_mb = n_v * actual_dim * 4 / 1e6
    q_mb = n_q * actual_dim * 4 / 1e6
    print(f"\nDone.  base.fbin: {n_b}×{actual_dim} ({base_mb:.1f} MB)")
    print(f"       variants.fbin: {n_v}×{actual_dim} ({var_mb:.1f} MB)")
    print(f"       queries.fvecs: {n_q}×{actual_dim} ({q_mb:.1f} MB)")
    print(f"       variant_map.json: {len(variant_map)} entries")


if __name__ == "__main__":
    main()

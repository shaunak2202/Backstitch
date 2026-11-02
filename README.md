# Backstitch

Background repair for graph vector indexes. CS 594 Vector Databases, UIC, Fall 2026.

An in-memory graph vector index where deletes return immediately and searches stay fast, because all repair runs in background workers. It combines SPFresh's background architecture, CONDA's connectivity-aware trigger, Greator's cheap neighbor replacement and Wolverine's path repair. The headline result: P99.9 search latency and recall over time, inline repair versus background repair.

**Status:** scaffold only. Nothing is built yet.

## Getting started

1. Copy the paper PDFs into `docs/papers/` (the list is in `docs/papers/README.md`).
2. Open Claude Code in this folder.
3. Paste the contents of `PROMPT.md`, or just say: "Read PROMPT.md and follow it."

## What's here

- `CLAUDE.md`: the rules and design decisions Claude Code loads in every session
- `PROMPT.md`: the one-shot build prompt
- `docs/project_plan.md`: the plan we presented
- `docs/papers/`: the papers (PDFs are gitignored)

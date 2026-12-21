# Repository guidance

Write readable code and document and comment behavior where readers need context.

Run and report the fixed handwritten formula benchmark for every new or changed
OCR or formula-recognition technique. Use the pinned source
[handwritten.pdf](docs/formula_benchmarking/handwritten.pdf),
[formula_answer_key.tex](docs/formula_benchmarking/formula_answer_key.tex), and
[reviewed manifest](docs/formula_benchmarking/manifest.json).

Follow the exact setup, prepare, recognize, and score commands in
[FORMULA_OCR.md](docs/benchmarks/FORMULA_OCR.md). It defines exact match and
token edit rate and explains how to add an engine using the external adapter or
run JSON format with the same canonical images. Report the benchmark version
and manifest hash, engine and settings, exact matches, token edit rate, and
timing. Keep generated images, run artifacts, and weights under `out/`.

## Hardware: one test at a time

All tests, benchmarks, and OCR/formula-recognition runs execute on a single
machine (the main laptop). Run only one test, benchmark, or recognition job at
a time: never in parallel, in the background alongside another run, or split
across subagents. Wait for each run to finish and report it before starting the
next, so runs don't compete for CPU, GPU, or memory and skew timing results.

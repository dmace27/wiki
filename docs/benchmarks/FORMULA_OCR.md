# Handwritten formula OCR benchmark

Run and report this benchmark for every new or changed OCR or
formula-recognition technique. The fixed input measures **recognition on
isolated crops**. The [historical Goodnotes pilot](#historical-goodnotes-pilot)
also covers page extraction, prose, and review. Production OCR accepts a whole
page through `OcrProvider::recognize(image_path)`, so page-oriented OCR changes
should also be tested through their normal extraction entry point.

## Dataset and reviewed correspondence

The [handwritten PDF](../formula_benchmarking/handwritten.pdf) has one physical
page with 36 numbered handwritten formulas. The
[TeX key](../formula_benchmarking/formula_answer_key.tex) has 36 numbered
entries in two consecutive lists. The [manifest](../formula_benchmarking/manifest.json)
records the visually checked mapping by handwritten number, one-based physical
page, numbered TeX entry, original key LaTeX, and visible reference LaTeX.

- The left column contains handwritten items 1–18 and the right column contains
  19–36. Read each column top to bottom. Items 12 and 13 map to key entries 13
  and 12 respectively. The other items map to their matching numbers.
- Items 1 and 6–13 omit grouping parentheses present in the key. Items 12 and
  13 write inverse functions using a superscript. The reference transcribes the
  sheet's notation.
- Item 7 has positive sine on the right. Its reference preserves that visible
  sign even though the key gives the correct calculus identity with a minus.
- Item 16 stops after a lone `s` following `cos α`. Its mapping and visible
  fragment are recorded and its crop is required in runs. Aggregate scores use
  the 35 complete formulas.

The manifest records explicit row and column bounds in pixels on the rendered
1517 × 1962 page, with an upper-left origin and exclusive right and bottom
edges. These boxes isolate formulas and omit the handwritten item numbers.
Preparation renders at 240 DPI using Poppler, applies the Goodnotes pilot's
bright-ink transform (maximum RGB channel, intensities up to 95 discarded and
the rest inverted with gain 4), fits the result to the nonwhite pixels, then
adds 12 white pixels on every side. It writes 8-bit grayscale PNGs at
compression level 0. The manifest pins both source file hashes and all 36
canonical PNG SHA-256 hashes. Review the page and crops again if the source,
boxes, or transcriptions change. Version any dataset change and preserve the
previous manifest for comparisons with existing scores.

## Prepare and test

From the repository root, install Python 3.11 or newer and Poppler's
`pdftoppm` and `pdfinfo`. On macOS with Homebrew use `brew install poppler`.
On Debian or Ubuntu the package is `poppler-utils`. The reference setup was
macOS arm64 with Poppler **26.11.0**, CPython **3.12**, and Pillow **13.0.0**.
Preparation verifies the actual bytes and allows any compatible build. If
hashes differ, use the reference setup or copy an already verified prepared
directory from it. Recognition and scoring can use that directory with only
Python and the chosen recognizer's dependencies. Do not replace the manifest's
hashes to get a run through validation.

```sh
export PYTHONDONTWRITEBYTECODE=1
base=out/formula-benchmark
bench=docs/benchmarks/formula_benchmark.py
python3 -m venv "$base/venv"
py="$base/venv/bin/python"
"$py" -m pip install Pillow==13.0.0
"$py" "$bench" prepare --output "$base/images"
"$py" -m unittest discover -s docs/benchmarks -p 'test_formula*.py'
```

Preparation takes a new output directory. Reuse the prepared directory for
every engine and give each run a new JSON filename. Generated PNGs, logs, score
JSON, environments, and optional weights belong under the ignored `out/`.

## Run an engine and score it

An external engine can be any executable that accepts the image path as its
final argument and writes one raw UTF-8 formula (preferably LaTeX) to stdout.
The benchmark starts it once per image. A successful empty stdout counts as an
observed blank. A nonzero exit or timeout aborts the run. Keep logging on stderr.
Install Tesseract and its English language data to try this text-only baseline
(`brew install tesseract` on macOS or `sudo apt-get install tesseract-ocr
tesseract-ocr-eng` on Debian or Ubuntu).

```sh
"$py" "$bench" recognize --prepared "$base/images" --output "$base/tesseract.json" \
  --engine tesseract --engine-version "$(tesseract --version | head -n 1)" \
  --preprocessing 'Canonical grayscale crop; eng; PSM 7' \
  --command sh -c 'exec tesseract "$1" stdout -l eng --psm 7' tesseract-adapter
"$py" "$bench" score --prepared "$base/images" "$base/tesseract.json" \
  > "$base/tesseract-score.json"
```

Use `--vision /path/to/formula-vision` or `--model /path/to/model` in place of
`--command …` for the existing Apple Vision driver or UniMERNet loader. The
[historical setup](#reproduce-locally) has the exact driver build, Python
dependencies, and pinned checkpoint download and hash. For UniMERNet, use the
Python interpreter from that model environment.

For a persistent engine or a batch API, write a run JSON directly. The
`recognize` command is a complete example producer of this schema:

- Top level contains integer `run_schema_version` (currently 1), the exact
  `benchmark` object copied from the prepared `images.json`, `metadata`, and
  `items`.
- `metadata` contains nonempty `engine`, `engine_version`, and `preprocessing`
  strings, an `environment` object, and nonnegative finite `setup_seconds`.
  Record the checkpoint or revision, device and relevant runtime versions,
  and all image transforms after the canonical crops. The built-in runner
  records system and Python versions, accepts repeatable `--environment`
  details, and records adapter configuration.
- `items` is keyed by all 36 stable IDs. Each value contains `image_sha256`
  (the SHA-256 of the canonical input PNG), `text` (raw recognizer output,
  including trailing whitespace), and `seconds` (finite, nonnegative elapsed
  recognition time for that item). Supply the excluded crop too. Store labels
  only in the manifest. Any experimental resizing, thresholding, or other
  transformation happens inside the adapter and is recorded in metadata.

The scorer checks dataset identity, the prepared image inventory and actual
PNG bytes, and every run item's hash. Missing and extra IDs are reported
together. An incomplete run, duplicate JSON key, wrong version or manifest
hash, or image mismatch exits nonzero without scores. The JSON report includes
benchmark identity, scoring version, input run hash, aggregate metrics, per-item
metrics, and exclusion reasons. Record the benchmark version and manifest
hash, engine configuration, exact matches, token edit rate, and recognition
time when reporting a run.

## Scoring definition (version 1)

Exact match is equality of the normalized token sequences. A LaTeX control
word (backslash and contiguous ASCII letters), a control symbol, or any other
non-whitespace character is one token. Levenshtein distance counts insertions,
deletions, and substitutions with unit cost. Per-item token edit rate divides
distance by that item's reference token count. The aggregate rate divides the
sum of distances by the sum of reference token counts. An observed blank has
one deletion per reference token. Insertions can take the rate above 100%.
Exact match rate divides exact matches by the 35 scored items. Recognition
time sums elapsed per-crop times for all 36 observations, excluding setup,
preparation, and scoring. External command startup is part of its per-crop
time.

The normalization rules are intentionally limited:

- Ignore whitespace, one surrounding math wrapper (`$`, `$$`, `\(…\)`,
  or `\[…\]`), presentation style commands, `\limits` and `\nolimits`, and
  explicit spacing commands `\,`, `\!`, `\:`, `\;`, `\quad`, `\qquad`,
  and backslash-space. Strip `\left`, `\right`, and `\middle` before visible
  parentheses, square brackets, escaped braces, or supported vertical bars.
  Preserve invisible delimiters and the visible delimiter tokens themselves.
- Treat `\dfrac` and `\tfrac` as `\frac`. Map the Unicode glyphs for minus,
  union, intersection, summation, times, centered dot, division, alpha, beta,
  theta, pi, omega, uppercase delta, and prime to their corresponding tokens.
  Treat `|` and `\vert` as `\mid`, distinct from division and double bars.
- Convert runs of Unicode superscript or subscript digits into the matching
  script with a single grouped argument. Ignore optional braces on a script
  containing one ASCII letter, digit, or one of the supported Greek symbols.
  Keep multi-token groups, case, punctuation, and all other commands.

This is a transcription metric. It preserves operator choice, fraction
structure, conditioning, scripts, and summation bounds. Algebraic rewrites,
alternate function spellings, changes in script ordering, and inferred
corrections to the handwritten formula can lose exact match.

## Reference runs

These single-machine runs used macOS 27.2.1 arm64, Python 3.12.16, and the
canonical dataset version 1 with manifest SHA-256
`c2259a56a53ee959103b2d9bab62bafcd4e8f9328cf18d79faf44f42b83aad21`.
UniMERNet ran on four CPU threads with PyTorch 2.7.1 and the pinned Tiny
checkpoint from the setup below. The model's default evaluation transform
used a 192 × 672 target. Vision used the driver below with revision 3,
accurate mode, and language correction disabled. Tesseract used the command
above.

| Engine | Exact matches | Token edits / reference tokens | Token edit rate | Recognition |
| --- | ---: | ---: | ---: | ---: |
| Vision draft + `qwen3.8:27b` | 24/35 | 47/605 | 7.77% | 122.13 s |
| UniMERNet Tiny 0.2.3 | 9/35 | 151/605 | 24.96% | 13.49 s |
| Apple Vision revision 3 | 2/35 | 469/605 | 77.52% | 3.82 s |
| Tesseract 5.5.5 | 0/35 | 553/605 | 91.40% | 1.52 s |

The `qwen3.8:27b` row measures `kc review extraction --suggest-dir` (December
21, 2026, Ollama 0.33.2, model ID `aaee06c39dcf`, prompt
`page-transcription-v1`, temperature 0, thinking off). Its driver runs Vision
and then the model on each crop, as production does for a page. The time
includes 40.8 s for the first crop, which loaded the model. Build and run it
with:

```sh
cmake --build --preset dev --target formula_page_model
"$py" "$bench" recognize --prepared "$base/images" --output "$base/qwen.json" \
  --timeout 300 --engine 'apple-vision draft + qwen3.8:27b' \
  --engine-version "$(ollama --version)" \
  --preprocessing 'Canonical grayscale crop; Vision draft hint' \
  --command "$PWD/build/dev/tests/formula_page_model" qwen3.8:27b
```

A rerun on December 22, 2026, after `--retry-failed` adopted the extraction OCR
decision and the vision model became configurable, gave the same scores for
the Vision, Tesseract, and `qwen3.8:27b` rows. Recognition took 3.76 s, 1.56 s,
and 88.33 s (Python 3.14.5; the slowest model crop took 6.91 s). The model name
came from `providers.llm.ollama.vision_model` in a new project's `kc.json`.
These runs measure the engines on crops. They do not run `kc extract`, so the
choice between OCR text and `blank` is covered by the extractor tests instead.

# Historical Goodnotes pilot

UniMERNet Tiny recovered fraction and summation structure on the four
Goodnotes pages. It made fewer formula token edits than Apple Vision on
thickened crops, but neither engine transcribed a complete sampled equation.
The opt-in prototype is a crop-to-LaTeX benchmark which writes unreviewed JSON
drafts. A formula recognizer needs isolated regions, while the current
`OcrProvider` receives one page image and its result is used as the entire
page transcription. Integrating the crop model as a page provider would
discard prose and require an untested formula detector and reading-order merge.

## Model and platform

- UniMERNet Tiny is a formula image-to-LaTeX model. The authors evaluate
  UniMERNet on handwritten expressions as well as printed and screen-capture
  expressions. The code and selected checkpoint list Apache-2.0 licenses.
  [Upstream code](https://github.com/opendatalab/UniMERNet) ·
  [Pinned checkpoint](https://huggingface.co/wanderkid/unimernet_tiny/tree/3f09ac4b1cd583be47ea20a7d7daef839473028a)
- Tested with CPython 3.12.16, UniMERNet 0.2.3, and PyTorch 2.7.1 CPU
  with four threads on macOS 27.2.1 arm64 (Mac17,9). The checkpoint is
  430,075,701 bytes (410 MiB). The tested model directory was 418 MiB on disk,
  the Python environment 894 MiB, and peak resident memory about 1.5 GiB.
  Linux, Windows, Intel macOS and GPU paths were outside this run. Apple
  Vision requires macOS 13 or later and the local recognition service.
- The model uses local config and tokenizer files and loads tensors with
  `weights_only=True`. Inference ran under a macOS network-deny sandbox.
  The setup downloads below fetch public weights and dependencies.
  The benchmark does not bundle these dependencies or model files.

## Results

The benchmark reused the original retained 150 DPI PNGs from physical pages
2, 6, 14 and 16, rendered with Poppler 26.11.0. Nine manually placed crops
cover the seven labeled equations and two nearby probability conditions.
Both engines received identical PNG bytes within each comparison. The base
preprocessing isolated the colored and white ink on a white background.
The second, exploratory pass widened it by one pixel with a 3×3 minimum
filter. Vision used the production adapter's revision 3, accurate mode,
`en-US`, and disabled language correction.

| Crop treatment | Engine | Exact equations | Exact conditions | Formula token edits | Failed critical checks | Load / recognize nine crops |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Base | Apple Vision | 0/7 | 1/2 | 81/188 (43.1%) | 10/13 | — / 0.96 s |
| Base | UniMERNet Tiny | 0/7 | 0/2 | 80/188 (42.6%) | 11/13 | 9.69 / 4.09 s |
| Thickened | Apple Vision | 0/7 | 0/2 | 97/188 (51.6%) | 12/13 | — / 0.97 s |
| Thickened | UniMERNet Tiny | 0/7 | 0/2 | 61/188 (32.4%) | 11/13 | 8.35 / 3.21 s |

| Physical page | Equation reference tokens | Base edits, Vision / UniMERNet | Thickened edits, Vision / UniMERNet |
| --- | ---: | ---: | ---: |
| 2 | 30 | 16 / 10 | 17 / 14 |
| 6 | 82 | 26 / 24 | 37 / 34 |
| 14 | 22 | 11 / 33 | 10 / 5 |
| 16 | 54 | 28 / 13 | 33 / 8 |

UniMERNet emitted fractions for the birthday and Bayes equations and
recovered the total-probability summation. The thickened page 16 summation
had the correct bounds and subscripts, but inserted an extra parenthesis and
used division for conditioning. On page 14 the model recovered the
conditional-probability fraction structure on the thickened crop while losing
the conditional bar and reading the intersection as division. Neither
recognizer passed the De Morgan union or intersection checks. The only
exact condition was Vision's base-crop `P(B) > 0`. Both engines recovered
the birthday complement subtraction.

Each LaTeX command and each remaining non-whitespace character counts as a
token. Exact match compares token sequences. The scorer equates selected
LaTeX and Unicode spellings, optional single-token script braces, and
presentation formatting. It ignores an inline condition's trailing prose
comma. It keeps case, fraction structure, conditioning versus division,
summation bounds, and the difference between zero and the letter O. The
[crop references](probability_formula_regions.json) use the original pilot's
seven labeled equations. They transcribe the visible stacked fractions,
explicit summation bounds, and the shorter product on the second birthday
line, where the handwriting jumps from 364 to an ellipsis. The critical
checks target the same 13 occurrences as the page pilot, scoped to these
crops. The endpoint subtraction check allows either case of k, while the
positivity checks require the event as well as the comparison. These rates
measure the crop benchmark under its own scoring
conventions. The previous full-page benchmark used line alignment and a
different exact-match rule.

Recognition time excludes extraction, cropping, and scoring. The measured
runs reused the Vision service after a first run whose initial image call
took 25.67 seconds. Vision's per-image timing includes launching the local
adapter driver. UniMERNet loads the model once per run and reuses it across
crops. These are single-machine wall times. Formula token edits quantify
correction distance. Crop selection effort, reviewer correction time, and
end-to-end speedup were unmeasured. The sample covers one writer and one
export style. Detector performance, other handwriting, and the separate
calculus and physics sheet were outside the benchmark.

A fresh setup reproduced every crop hash, raw recognition output, and
accuracy score across both crop treatments.

## Reproduce locally

From the repository root, after building `kc`, use a new output directory
for each run. The extraction command opens a scratch project and retains the
full PNGs for review. Exit 4 means OCR read nothing on some page with marks on
it; all four requested pages may still be available.

```sh
(
set -e
export KC_FORMULA_OUT=out/formula-ocr-repeat
export PYTHONDONTWRITEBYTECODE=1
mkdir -p "$KC_FORMULA_OUT/model"
uv venv --python 3.12 "$KC_FORMULA_OUT/venv"
uv pip install --python "$KC_FORMULA_OUT/venv/bin/python" \
  -r docs/benchmarks/formula-ocr-requirements.txt

revision=3f09ac4b1cd583be47ea20a7d7daef839473028a
for file in config.json preprocessor_config.json tokenizer.json tokenizer_config.json unimernet_tiny.pth; do
  curl -fLSs --retry 2 \
    "https://huggingface.co/wanderkid/unimernet_tiny/resolve/$revision/$file" \
    -o "$KC_FORMULA_OUT/model/$file"
done
(cd "$KC_FORMULA_OUT/model" &&
  printf '%s\n' '6f7608624e2d7549c7f0f05fcfbe073ae521328cf70f1d46374d96f9881d7371  unimernet_tiny.pth' |
  shasum -a 256 -c)

clang++ -std=c++23 -fobjc-arc -I libs/extraction/include \
  -framework Foundation -framework Vision docs/benchmarks/formula_vision.cpp \
  libs/extraction/src/apple_vision_ocr.mm -o "$KC_FORMULA_OUT/formula-vision"

python="$KC_FORMULA_OUT/venv/bin/python"
"$python" docs/benchmarks/probability_ocr.py extract \
  --kc build/dev/apps/kc/kc --pdf PorbabilityGoodnotes.pdf \
  --provider apple-vision --output "$KC_FORMULA_OUT/extraction"
"$python" docs/benchmarks/formula_ocr.py crop \
  --extraction "$KC_FORMULA_OUT/extraction" --output "$KC_FORMULA_OUT/crops"
"$python" docs/benchmarks/formula_ocr.py crop --thicken \
  --extraction "$KC_FORMULA_OUT/extraction" --output "$KC_FORMULA_OUT/crops-thick"

for style in crops crops-thick; do
  "$python" docs/benchmarks/formula_ocr.py recognize \
    --vision "$KC_FORMULA_OUT/formula-vision" --crops "$KC_FORMULA_OUT/$style" \
    --output "$KC_FORMULA_OUT/vision-$style.json"
  sandbox-exec -p '(version 1) (allow default) (deny network*)' \
    "$python" docs/benchmarks/formula_ocr.py recognize \
    --model "$KC_FORMULA_OUT/model" --crops "$KC_FORMULA_OUT/$style" \
    --output "$KC_FORMULA_OUT/unimernet-$style.json"
  "$python" docs/benchmarks/formula_ocr.py score \
    "$KC_FORMULA_OUT/vision-$style.json" "$KC_FORMULA_OUT/unimernet-$style.json" \
    > "$KC_FORMULA_OUT/scores-$style.json"
done

"$python" -m unittest discover -s docs/benchmarks -p 'test_formula_ocr.py'
)
```

For a different document, use `recognize --model` on a local directory of
individual formula PNGs. The Goodnotes `score` command requires the labeled
crop IDs and matching image hashes across engines.

## Review and compilation

Draft JSON is outside the project database. Open the retained full page with
`kc review extraction SOURCE_ID --page 14 --open-image` in the scratch
project. Check the whole page, incorporate any useful formula drafts into
verified UTF-8 page text, and submit that text with
`kc review extraction SOURCE_ID --page 14 --text-file corrected-14.txt`.
Accepting the existing OCR draft is appropriate only after inspecting the
full page. Keep `--require-review` on this Goodnotes extraction because
other pages' embedded text also needs checking.

In the fresh verification project, all four OCR pages had status
`ocr_unreviewed` and matching original PNG hashes. Compilation restricted
to this source returned `no_evidence` and created zero model runs. In a copy,
submitting the reviewed page 14 transcription released only that page and
preserved its OCR provenance and image hash. The deterministic benchmark
tests cover crop integrity, normalization, missing text, critical errors,
and mismatched inputs. The development and ASan/UBSan suites each passed
169/169.

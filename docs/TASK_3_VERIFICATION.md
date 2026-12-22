# Task 3 verification record

The November 27, 2026 release check covers the explicit PDF review override in
`5ea7966` with the regression tests added alongside this record. The November
26 pilot used `e0d1b7a`. Its extraction, model, and Obsidian results are
retained below under their original conditions.

## November 29 follow-up — handwritten formulas

The [local formula OCR benchmark](benchmarks/FORMULA_OCR.md) compares
UniMERNet Tiny with the existing Apple Vision adapter on identical crops
from pages 2, 6, 14 and 16. Both recovered 0/7 complete equations. The
thickened-crop pass lowered UniMERNet's token edit rate to 32.4%, compared
with Vision's 51.6%, while 11/13 critical checks still failed for UniMERNet.

The opt-in benchmark writes draft LaTeX to local JSON files. A fresh
scratch extraction kept the four full PNGs and all four pages pending.
Compilation returned `no_evidence` with zero model runs. In a copy of the
project, submitting the reviewed page 14 transcription released only that
page and kept the image hash and OCR method. Six deterministic benchmark
tests passed. The development and ASan/UBSan suites each passed 169/169.

## November 27 release gate — embedded PDF text

**Migration.** A populated schema-007 project upgraded through migration 008.
Legacy native and unreviewed OCR pages acquired methods `native` and `ocr`.
Previously reviewed and failed pages acquired `unknown`, since their original
method cannot be inferred from status. All four retained their status and
started with `require_review = 0`. Running the migrator again skipped 008
and preserved a subsequently set flag. For an existing Goodnotes extraction,
run `kc init`, then `kc extract SOURCE_ID --force --require-review` to gate
the embedded text. A force refresh replaces current reviewer transcriptions.

**Review and compiler behavior.** The deterministic mixed-page test checks
that flags survive cache reuse and forced extraction of the same version.
An explicit source filter still excludes the flagged page. Correction makes
the edited text eligible. Acceptance preserves the inspected text and native
method and releases only the accepted page. Both the development and
ASan/UBSan suites passed **166/166**. From the repository root, repeat the
two gate tests with the following commands. Use the sanitized preset in both
commands for the sanitizer build.

```sh
cmake --build --preset dev
ctest --preset dev -R 'extraction review override upgrades|suspect native PDF text' --output-on-failure
```

**Real-PDF rerun.** A fresh project used the stock extractors and the two local
PDFs. The compiler requests below used explicit source IDs.

| Check | Observed result |
| --- | --- |
| Extract all 59 Goodnotes pages with `--require-review` | All 58 pages with embedded text required review. Page 1 failed OCR, so extraction reported `ocr_failed` while retaining the other pages. |
| Compile Conditional Probability before review | `no_evidence` and zero rows in `model_runs`. Trying to accept failed page 1 returned `invalid_state`. |
| Correct physical page 14 using the pilot transcription | Page 14 became `reviewed` with method `native`. The other 57 native pages still required review. |
| Force extraction again without repeating the flag | All 58 native pages required review again. After reapplying the page 14 correction, the compiler sent only page 14. |
| Combine textbook page 20 and Goodnotes pages 2 and 14, in that order | With `--review-page 2 --review-page 3`, both notes pages required review. The compiler sent only mixed-PDF page 1, the textbook page. |

A local test receiver recorded the physical page numbers in the two outgoing
model requests and stopped before inference. The CLI results, page selections,
and CTest logs for this rerun are local under `out/review-gate/`. This gate
verifies evidence selection when the operator flags suspect pages. Automatic
identification of unreliable embedded text remains open.

## November 26 pilot — deterministic verification

The development and ASan/UBSan CTest suites each passed **164/164** on
macOS arm64. The integration suite exercises initialization, source import
and extraction, correction, proposal validation, preview-bound approval,
atomic apply, immutable source copies, and FTS search. It uses deterministic
model and extraction fixtures where applicable.

## Real probability workflow

The fresh test project applied seven migrations and imported two independent
sources. The textbook excerpt supplied 64 rendered pages, including 59
with usable native text. Initial extraction recorded five failed textbook
pages while Tesseract was still unavailable, so that count is specific to
the initial run, which took 15.24 seconds. The Goodnotes export supplied
59 rendered pages. Its
embedded recognition layer was treated as native on 58 pages by default,
even where the visible equations disagreed with the extracted text.

For the pilot, a process-local `pdftotext` wrapper forced Tesseract 5.5.5 to
read the Goodnotes page images. This took 23.75 seconds with one OCR thread.
Of 59 pages, 58 returned OCR text and one returned no usable text. Four
pages (2, 6, 14, and 16) were visually inspected and corrected with
`kc review extraction --text-file`. The remaining 54 OCR pages stayed
unreviewed and were excluded from compilation. The corrections preserve
the cited mathematical content and omit peripheral or misleading source
wording where appropriate.

## OCR sample

The score below uses visually aligned prose excerpts from the four reviewed
pages. Prose is lowercased, punctuation is ignored, and whitespace is
normalized before counting character edits. A formula counts as recovered
only if its full linearized expression appears in OCR text after stripping
whitespace. These are sampled error counts, with no corpus-wide estimate.

| Goodnotes PDF page | Prose edits / reference characters | Formulas recovered exactly |
| --- | ---: | ---: |
| 2 | 39 / 90 | 0 / 2 |
| 6 | 111 / 226 | 0 / 2 |
| 14 | 30 / 62 | 0 / 1 |
| 16 | 35 / 69 | 0 / 2 |
| **Total** | **215 / 447 (48.1%)** | **0 / 7** |

The pilot needed manual transcription for all four selected notes pages.
Tesseract's fallback and the PDF's embedded recognition both warrant
review before their handwritten mathematics is used in a proposal.

## Local model and proposal review

The Mac identified itself as `Mac17,9` with 48 GiB of RAM. Ollama 0.33.2
ran `gemma3:12b` (11.8B parameters, Q4_K_M, digest prefix
`b92b218582c5`) on the GPU with a 32,768-token context and approximately
8.3 GB reported resident by Ollama. The textbook-only Birthday Problem
request took 48.19 seconds and the corrected Goodnotes-only Bayes Rule
request took 38.40 seconds. Both returned parseable replies that were
rejected because the supplied citation byte ranges did not match their
quotes. The unmodified workflow yielded **0/2 valid proposals**. The
redacted failure records do not provide a per-citation denominator.

A temporary loopback bridge offered Gemma numbered spans from evidence the
compiler had selected. Using a small response schema, it translated the
chosen numbers to verbatim quotes and UTF-8 byte ranges and passed proposals
through the normal CLI validator. Earlier variants that asked for a larger
proposal either stalled or returned incomplete structured output. In the
final model-assisted pass, responses took 4.79–7.35 seconds in Ollama. Three
proposals persisted, and one encountered a database lock during a concurrent
apply. One earlier candidate also cited a textbook span with a control
character and failed rendering validation.

The assistant reviewed the exact previews and compared claims with the
rendered source pages. Sample Spaces used the model-assisted explanation.
The Birthday Problem, Conditional Probability, and Bayes Rule drafts
needed reviewer edits for notation or mathematical conditions. The bridge
submitted those edits with exact spans from compiler-selected evidence, so
approval, application, and indexing could be exercised. These edits are
part of the pilot, not evidence of unattended model quality. All 11 final
proposal citations also matched the independently recomputed UTF-8 byte spans.

## Applied articles and search

| Article | Physical PDF pages linked | Search query |
| --- | --- | --- |
| Sample Spaces | Textbook 20, Goodnotes 2 | `possible outcomes` |
| Birthday Problem | Textbook 30, Goodnotes 6 | `shared birthday` |
| Conditional Probability | Textbook 63, Goodnotes 14 | `conditional probability` |
| Bayes Rule | Goodnotes 16 | `total probability` |

For each article, the exact reviewed Markdown matched the applied file
byte for byte. Approval alone did not create the article. The copied PDFs
matched the original SHA-256 hashes, and each query returned its intended
article. A preview token changed after the temporary model configuration
was restored. The pilot refreshed the preview and verified that the
rendering and citation evidence were identical before approving it.

## Obsidian citation check

In Obsidian 1.12.7, the Sample Spaces article's rendered footnotes were
clicked in Reading view. The copied textbook opened at PDF page **20**
and the copied Goodnotes scan opened at PDF page **2**. The PDF viewer's
page field and visible page agreed in both cases. The numbers are physical
PDF pages, which can differ from the printed page numbers in the book.
If page navigation fails in another version, the cited file remains in
the vault's `_sources/` directory and the footnote label gives the page
number to enter in the PDF viewer.

## Release coverage still open

The pilot and override rerun covered two probability PDFs and a three-page
mixed fixture assembled from them. Typed scans, unrelated mixed-source files,
Markdown from unrelated subjects, isolated peak memory at semester scale,
and failure recovery on a semester-sized corpus require separate test data.
The default workflow's citation validation and handwritten extraction
failures keep the real-notes release gate open.

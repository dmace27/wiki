# Probability workflow error report and possible fixes

November 26, 2026 · Knowledge Compiler revision `e0d1b7a` · macOS arm64

The pilot imported and rendered both PDFs, then produced four searchable articles
in an isolated vault after manual transcription, temporary model assistance, and
draft review. Both stock Gemma requests failed. The Goodnotes export's existing
text layer let incorrect handwriting recognition bypass OCR review. These are the
two issues with the greatest effect on whether the normal workflow can be trusted.
The development and sanitizer suites each passed 164/164 tests. Obsidian 1.12.7
opened the two clicked citations at physical PDF pages 20 and 2. See the
[verification record](TASK_3_VERIFICATION.md).

## Extraction and source evidence

### 1. The Goodnotes text layer bypassed review

**Observed.** The default extraction marked 58 of 59 Goodnotes pages as
`native`. The sampled text layer scrambled words, operators, layout, and
conditional-probability notation. For example, the comparison between
`P(A|B)` and `P(B|A)` on page 14 was extracted as `P(A/B) F P(B) A)`.
The native-text check looks for a small number of visible and substantive
bytes. It does not measure whether the extracted text matches the page.
Native pages are eligible for compilation without an explicit review.
[Default result](../out/probability-workflow/extract-goodnotes-default.json),
[page 14 text layer](../out/probability-workflow/review/native-14.txt),
[native-text check](../libs/extraction/src/extractor.cpp#L379),
[compiler eligibility](../libs/compiler/src/compiler.cpp#L472).

**Possible fixes.** Add a source- or page-level override to route handwriting
or suspect embedded text to review before compilation. Record how text was
obtained independently of its review status. For automatic routing, evaluate
image coverage, invisible text, and extraction quality together. Treat document
metadata and producer names as hints because exports can contain a mix of
typeset and handwritten pages. The explicit override is a practical first
option while heuristics are being measured. Test that readable typeset pages
remain available and that questionable text is gated in a mixed document.

**Implemented.** The [extraction review override](CLI_CONTRACT.md#state-transitions)
supports a whole PDF or selected physical pages. In an isolated rerun,
all 58 Goodnotes pages with embedded text were held for review and compilation
returned `no_evidence` before making a model request. Correcting page 14
released it for compilation and retained its native extraction method. Page 1
still failed OCR. In a mixed PDF assembled from the original sources, the
typeset textbook page stayed eligible while both selected Goodnotes pages
required review.

### 2. Tesseract lost prose and formulas on handwriting

**Observed.** The forced OCR pass returned text on 58 pages and no usable
text on Goodnotes page 1. The four sampled pages had 215 character edits per
447 normalized reference characters (48.1% prose error), and none of seven
sampled formulas was recovered exactly. Corrections covered pages 2, 6, 14,
and 16. The remaining 54 OCR pages stayed unreviewed and were excluded from
compilation. The error rate describes the sampled regions.
[OCR result](../out/probability-workflow/extract-goodnotes-ocr.json),
[scored samples](../out/probability-workflow/review/ocr-sample.txt).

**Implemented.** The [extraction guide](../libs/extraction/README.md) covers
the opt-in `apple-vision` provider and `--ocr-page N` / `--ocr-all` switches.
Selected pages bypass embedded text, retain the rendered PNG and provider
provenance, and stay out of compilation until reviewed. Tesseract remains
the default. Apple documents that Vision recognition runs on-device.
[Apple Vision text recognition](https://developer.apple.com/documentation/vision/recognizing-text-in-images).

**November 29 pilot rerun.** Both providers used identical 150 DPI renders
of the original PDF (matching image SHA-256 for all four pages). The Mac
ran macOS 27.2.1 on arm64 with Poppler 26.11.0, Tesseract 5.5.5 (`eng`), and
Apple Vision request revision 3 (`en-US`, accurate, language correction off).
All four OCR drafts per provider were persisted as `ocr_unreviewed`. The
automatic OCR attempt on physical page 1 found no usable text with either
provider. Whole-PDF extraction took 12.26 seconds with Tesseract and 36.10
seconds with Vision. The runs did not use identical sandbox conditions, and
these elapsed times include Poppler rendering and native extraction.

| Goodnotes page | Prose edits / reference chars, Tesseract → Vision | Exact formulas, Tesseract → Vision | Operator checks failed, Tesseract → Vision | Reviewer correction time |
| --- | ---: | ---: | ---: | --- |
| 2 | 39/90 → 20/90 | 0/2 → 0/2 | 4/4 → 4/4 | Unmeasured |
| 6 | 111/226 → 29/226 | 0/2 → 0/2 | 2/2 → 1/2 | Unmeasured |
| 14 | 30/62 → 9/62 | 0/1 → 0/1 | 2/3 → 3/3 | Unmeasured |
| 16 | 35/69 → 11/69 | 0/2 → 0/2 | 4/4 → 3/4 | Unmeasured |
| **Total** | **215/447 (48.1%) → 69/447 (15.4%)** | **0/7 → 0/7** | **12/13 → 11/13** | — |

Prose CER is the aggregate Levenshtein distance on the same visually
aligned excerpts as the original pilot, lowercased and normalized to
space-separated alphanumeric tokens. Exact recovery matches the reviewed
linear formula spelling after removing whitespace. The 13 targeted
operator checks count missing or corrupt occurrences. The annotations
account for a few explicit glyph equivalents and for the Bayes denominator
appearing on its own line. For example, Vision wrote `P(B) > O` on page 14
and `>o` on page 16, dropped page 6's complement subtraction, and read the
total-probability summation as `7`. Column and fraction order could also
break. These four pages show better prose recognition and continued need
for visual transcription of the math. They cover one PDF and provide no
estimate of corpus-wide accuracy or reviewer time savings.

**Local formula follow-up.** On identical hand-cropped regions from these
pages, UniMERNet Tiny and Vision each recovered 0/7 complete equations.
With stroke thickening, UniMERNet lowered formula token edits to 61/188
(32.4%) versus Vision's 97/188 (51.6%), but still failed 11/13 critical
checks. UniMERNet recovered some fraction and summation structure. The
opt-in pilot produces local draft LaTeX for review. See the
[crop benchmark, setup, and review workflow](benchmarks/FORMULA_OCR.md).

The initial Vision run inside the restricted process failed on all four
sample pages. With access to the macOS recognition service, the same
adapter recovered text locally. A repeat with `--require-review` produced
identical sample text and image hashes for both providers. Compilation
returned `no_evidence` before making a model request. Submitting the existing
page 14 transcription through `kc review extraction` marked only that page
reviewed and preserved its OCR method and image hash.

No timed human correction session was conducted. The benchmark's `correct`
command records per-page elapsed
time from opening the image through submitting verified text. The historical
manual transcriptions had no recorded timings.

#### Reproduce the four-page benchmark

After building `kc`, run from the repository root. Use a fresh output path
per provider. The script retains the scratch project, image hashes, and raw
OCR drafts. The checked-in alignments refer to one-based lines in the
measured runs. Recheck them against the rendered pages if the output changes.

```sh
python3 docs/benchmarks/probability_ocr.py extract \
  --kc build/dev/apps/kc/kc --pdf PorbabilityGoodnotes.pdf \
  --provider apple-vision --output out/ocr-improvement/vision-repeat
python3 docs/benchmarks/probability_ocr.py score \
  --output out/ocr-improvement/vision-repeat \
  --alignment docs/benchmarks/probability_ocr_vision.json
python3 docs/benchmarks/probability_ocr.py correct \
  --kc build/dev/apps/kc/kc --output out/ocr-improvement/vision-repeat --page 14
```

For Tesseract, use `--provider tesseract`, a fresh output path, and
`probability_ocr_tesseract.json`. To measure correction times, repeat
`correct` for all four pages in each scratch project. Record the reviewer
and vary provider order across reviewers to account for familiarity.

### 3. Partial extraction obscured why specific pages failed

**Observed.** The first textbook run rendered all 64 pages, retained 59 as
native, and reported `ocr_failed` for pages 1, 5, 9, 17, and 61 while
Tesseract was unavailable. The record does not establish the cause of each
page's failure. Goodnotes page 1 failed both the default and forced runs.
The textbook log contains 388 bad annotation destination warnings and
11 nonconformant codestream warnings. Those counts are log entries. All 64
images were retained, and no page failure was attributed to a specific
warning. [Textbook result](../out/probability-workflow/extract-textbook.json),
[extraction log](../out/probability-workflow/extract-textbook.log).

**Possible fixes.** Preflight the renderer, text extractor, OCR executable,
and language data independently. Record page outcomes such as blank,
insufficient embedded text, OCR unavailable, OCR empty, and render failure.
Use a confidence-aware blank-page check and give ambiguous sparse pages a
review path. Summarize repeated decoder warnings by stage and expose their
raw count on demand. Support retrying failed pages while retaining earlier
page versions and citations. First rerun the failed textbook pages with the
dependency available to see which cases remain.

### 4. Extracted control characters broke citation rendering

**Observed.** An assisted Birthday Problem proposal cited a span containing
an extracted control character. The CLI rejected it with
`Markdown text must not contain control or format characters`. A later
test excluded affected spans and used valid evidence from both PDFs.
The failed response was superseded in the pilot artifacts. The verification
record and the bridge's span filter document the incident.
[Verification record](TASK_3_VERIFICATION.md#local-model-and-proposal-review),
[pilot filter](../out/probability-workflow/citation-pilot.py).

**Possible fixes.** Detect unsuitable spans before offering them to the
model. Prefer clean adjacent spans when the evidence still supports the
claim. If a cleaned display is needed, retain the original extracted bytes
and use explicit, tested mappings from display text back to source ranges.
Keep Markdown rendering validation and exact-span verification in place.
Exercise control marks, line breaks, ligatures, and meaningful Unicode
formatting separately so cleanup preserves mathematical meaning.

## Model output and review

### 5. Stock Gemma did not produce valid citation offsets

**Observed.** Textbook-only Birthday Problem and Goodnotes-only Bayes Rule
both returned proposals that failed the quote-to-byte-range check. They took
48.19 and 38.40 seconds, respectively. The failures establish a mismatch
between the quote and the referenced substring. The redacted audit cannot
show whether each mismatch came from counting bytes incorrectly, rewriting
the quote, selecting the wrong span, or a combination. All 11 final spans
passed an independent check after the assisted workflow.
[Birthday error](../out/probability-workflow/compile-stock-birthday.json),
[Bayes error](../out/probability-workflow/compile-stock-bayes.json),
[validator](../libs/models/src/proposal_validator.cpp#L54).

**Possible fixes.** Have application code select and describe eligible
source spans with opaque IDs, then ask the model to choose IDs for each
claim. Resolve IDs into verified UTF-8 offsets and quotes on the server
and reject out-of-set IDs. An alternative is exact quote lookup within one
specified page, with ambiguous matches returned for review. Numeric span
selection is worth testing first because it removes offset arithmetic
from generation and worked with a small output schema in the pilot.
Evaluate precision on repeated quotes, Unicode, stale revisions, and
claims that need multiple spans.

**Implemented and measured on November 27.** Stock `kc compile` now gives
Gemma numbered excerpts. ModelRunner resolves selected IDs into exact page
quotes and half-open UTF-8 byte ranges for blocks and related concepts. The
compiler preserves these bytes through storage and preview. Older proposals
with whitespace-normalized quotes remain readable.

The rerun used the original pilot's retained sources, extracted pages and
reviewer corrections in an isolated project, with stock Ollama `gemma3:12b`
and the same source filters as the baseline. Both create proposals passed
validation and read-only preview, improving from **0/2 to 2/2**. A separate
check encoded each stored page and quote as UTF-8 and compared
`page_bytes[start_char:end_char]` directly with the quote.

| Stock request | Selected pages | Cited physical pages | Exact citation occurrences |
| --- | ---: | --- | ---: |
| Birthday Problem, textbook | 7 | 29, 30, 31 | 9/9 |
| Bayes Rule, corrected Goodnotes | 1 | 16 | 9/9 |

The count covers every stored citation occurrence, including repeated use
across claims. It measures citation integrity. For example, the Bayes draft
mentions spam filtering without support in the selected excerpts. Both drafts
remain pending review. The local [Birthday Problem preview](../out/citation-validation/birthday-preview.json)
and [Bayes Rule preview](../out/citation-validation/bayes-preview.json) include
the generated claims and their evidence.

### 6. Full proposal generation was brittle and slow

**Observed.** A first bridge variant returned an invalid evidence selector,
and a long-running attempt was interrupted during diagnosis. A subsequent
JSON-mode batch failed all four requests. Two answers had unterminated
strings, one was missing `related_concepts`, and one had a delimiter error.
The bridge converted these to HTTP 502, and the CLI surfaced a generic model
failure. In the revised small-schema pass, Gemma generated the explanation
and support IDs in 4.79–7.35 seconds. The temporary adapter assembled the
application-owned fields. The stock and assisted runs used different
prompts and contracts, so their timings do not isolate schema size.
[First bridge run](../out/probability-workflow/citation-pilot-first-attempt.log),
[JSON-mode run](../out/probability-workflow/citation-pilot-json-mode.log),
[small-schema timings](../out/probability-workflow/citation-pilot-revised-gemma.log).

**Possible fixes.** Keep proposal IDs, operation, metadata, and citation
coordinates under application control. Compare one compact claim list
against per-section generation with explicit output budgets. Bound evidence
by tokens and page count, preserve source diversity, and expose omitted
evidence to reviewers. Distinguish transport failure, output limit, malformed
JSON, invalid selector, and validation failure in redacted diagnostics.
Consider one bounded retry for errors with a clear retry path. Record model
success, validation success, and proposal persistence as separate outcomes.

### 7. Exact citations did not guarantee useful or correct prose

**Observed.** Early Sample Spaces prose included raw selector markers and
cited headings with weak support. The first Conditional Probability draft
omitted the condition `P(B) > 0`. Bayes Rule initially misstated when the
reversal was useful and left out prerequisites for its conditional
probabilities. A Birthday Problem draft needed a clearer complement formula,
explicit assumptions, and the range in which the falling product applies.
The final Sample Spaces note used a revised assisted draft. The other three
used reviewer edits. [Early previews](../out/probability-workflow/),
[reviewer edits](../out/probability-workflow/review/approved-edits.json).

**Possible fixes.** Require each claim's supporting spans to cover its
definitions, assumptions, and examples. Show that mapping next to the exact
preview and provide a first-class edit-and-repreview path that records
reviewer changes. Penalize headings as sole evidence and prevent raw
selector markers from leaking into rendered text. Evaluate mathematical
conditions and semantic support independently of quote accuracy. If
source notes contain mistaken or ambiguous wording, keep the original
page accessible and label any reviewer correction or interpretation.

## Project state and approval

### 8. A concurrent apply blocked proposal persistence

**Observed.** A Conditional Probability model request completed while
another article was being applied. Proposal publication returned
`could not persist proposal: database is locked`. The sequential
reviewer-edited run succeeded. The repository currently sets a five-second
SQLite busy timeout. The observation does not pinpoint which lock or
statement held up publication.
[Verification record](TASK_3_VERIFICATION.md#local-model-and-proposal-review),
[SQLite setup](../libs/storage/src/database.cpp#L55),
[compiler persistence call](../libs/compiler/src/compiler.cpp#L651).

**Possible fixes.** Measure write-lock hold times in the apply path before
adjusting the timeout. Consider shortening transaction scope where it is
compatible with the durable file journal. Compare an explicit single-writer
queue with bounded retry of only the proposal commit. On retry, recheck
evidence versions and the base article and reuse generation only while
those inputs remain current. Add a two-process case that overlaps compile
and apply and checks for one durable proposal, no duplicate publication,
and a clear contention diagnostic if retries are exhausted.

### 9. Restoring model configuration invalidated preview tokens

**Observed.** Switching from the temporary Ollama bridge back to the stock
endpoint changed the edited proposals' tokens. The fresh previews had
identical rendered output hashes and citation evidence. The preview-token
contract incorporates the complete project configuration, so a token
change on a model-only edit is consistent with the current contract. The
pilot refreshed previews before approving them.
[Token construction](../libs/vault/src/vault_writer.cpp#L888),
[before and after preview artifacts](../out/probability-workflow/).

**Possible fixes.** Keep the current protection and show which dependency
invalidated the token so a reviewer can tell configuration drift from an
article edit. Alternatively, version the token format and bind only
settings used for rendering, path resolution, evidence integrity, and
publication. Keep generation settings in the model audit. Compare both
approaches with tests for model-only changes, destination changes, source
copy conflicts, evidence revisions, and edits made after approval.

## Pilot tooling and environment issues

These failures occurred while operating or instrumenting the trial.

| Incident | Possible fix for a repeatable pilot |
| --- | --- |
| Restricted shell could not connect to local Ollama until loopback access was granted. Missing Tesseract and initial PATH discovery for Poppler added setup time. | Preflight from the same environment that launches the CLI. Test tool discovery, model presence, and local endpoint reachability separately. |
| First OCR override matched the original filename, but extraction invokes adapters against a private file named `source.pdf`. That attempt still trusted embedded text. | Prefer a product-level override. For the experiment, scope any replacement tool to the single extraction invocation and verify the resulting page statuses. |
| The sandbox denied the timing tool's `sysctl kern.clockrate` query, although elapsed time was recorded. Some machine probes also lacked access. | Use a monotonic wall-clock timer and collect system metrics separately. Record which memory measurement belongs to the CLI, the OCR process, or Ollama. |
| A health check used GET against a bridge serving POST and received HTTP 501. Some 502s followed bridge failures or interruption. Stopping the test bridge printed `KeyboardInterrupt`. | Add a dedicated readiness endpoint and distinguish shutdown, cancelled requests, and rejected model output in logs. Archive each variant's exact request settings and summary. |
| Obsidian automation hit an expired control continuation, a System Events syntax error and timeout, an unavailable CLI, and a shell read-only variable error. Opening a folder directly did not register the test vault. The first PDF capture ran before the viewer rendered the page. Closing the isolated instance disconnected before its debug command returned. | Use a dedicated profile and a time-bounded run. Wait for the actual PDF canvas and page field, assert the exact vault and file, and treat listener shutdown as the endpoint cleanup check. Preserve the successful page-number assertions separately from harness failures. |

## What to test first

1. Pair **evidence review for suspect PDF text** with **server-resolved
   citation IDs**. Rerun both stock concepts without the pilot bridge or
   replacement executable and record how many valid proposals reach review.
2. Compare handwriting adapters on labeled prose and math, then measure the
   time required for a user to make a page compile-ready. Include pages whose
   embedded text looks plausible but has a wrong operator or denominator.
3. Exercise concurrent apply and proposal publication, stale preview
   handling, and partial extraction retry with realistic files. Check that
   approved bytes, historical citations, and the search index remain consistent.
4. Expand to typed scans, mixed PDFs, and Markdown from unrelated subjects
   before measuring semester-sized workload, recovery, and usefulness. The
   other release tasks in the finish plan are tracked separately from the
   observed failures in this pilot. [Current status](../STATUS.md).

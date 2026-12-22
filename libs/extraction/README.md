# Extraction library

The extraction library implements MVP step 1B.

## Pipeline

- Markdown and text sources are read from their immutable retained copy and
  become one logical page with `native` text status.
- PDFs are rendered at 150 DPI with Poppler's `pdftoppm`. Every rendered page
  receives a numbered `source_pages` row and a retained PNG under
  `.knowledge-compiler/pages/<source_version_id>/<run_id>/`.
- Poppler's `pdftotext` attempts native extraction one page at a time.
- Pages without usable native text and pages explicitly selected for OCR go
  to the configured local `OcrProvider`.
- Successful OCR is deliberately marked `ocr_unreviewed`. Failed or unusable
  OCR is stored as `failed` with empty text; it is never presented as native or
  reviewed text.

- When OCR finds no text, `blank_page.cpp` checks the image. A page that shows
  only one color, or a pattern repeating across the whole page (a decorated
  cover, ruled lines, a grid), is stored as `blank`. That is not a failure. Any
  other mark, such as a drawing, keeps the page `failed` so a reviewer sees it.
  A photographed or scanned empty page usually has shadows or noise and also
  stays `failed`.

The native-text usability guard rejects whitespace and tiny PDF extraction
artifacts. Text must contain at least four visible bytes and two substantive
characters before the pipeline skips OCR. Successful nonblank OCR remains
review-gated as `ocr_unreviewed`, including short labels and formula fragments.

## Configure handwriting OCR

Use these `providers.ocr` settings in `kc.json`.

```json
{"default": "apple-vision", "language": "en-US"}
```

`apple-vision` uses the macOS 13+ on-device Vision framework at accurate
recognition level, request revision 3, and with language correction disabled
to avoid dictionary rewrites. It treats the image as text and returns Vision's
observations as lines. The default `eng` value maps to `en-US`. Other Vision
languages use the framework's language tags. For the Tesseract baseline,
set `default` to `tesseract` and use a Tesseract language such as `eng`.
The chosen provider is the only OCR engine tried.

For a handwritten PDF, `kc import --handwritten FILE` selects `apple-vision`,
OCR, and review for every page, independent of these settings except
`language`. The options below control individual pages of mixed PDFs.

```sh
kc init
kc extract SOURCE_ID --ocr-page 2 --ocr-page 6 --ocr-page 14 --ocr-page 16
kc review extraction SOURCE_ID --page 14 --draft-out page-14.txt --open-image
kc review extraction SOURCE_ID --page 14 --text-file page-14.txt --expect-text-sha256 DRAFT_SHA256 --preview
kc review extraction SOURCE_ID --page 14 --text-file page-14.txt --expect-text-sha256 DRAFT_SHA256
```

Use `--ocr-all` for a fully handwritten PDF. Use `--force` when applying the
override to previously extracted pages. Migration 009 defaults existing pages
to their prior native-first behavior and stores new OCR overrides per source
version. Future forced runs keep those pages on the OCR path, while clearing
their previous approval. Apply the selection again for a new source version.
Pages outside the selection follow the native-first policy. Pair selected
OCR with `--require-review` when embedded text across the PDF is suspect, or
use `--review-page N` to hold individual pages' existing text for review.

Compare each OCR draft against the page image. `--draft-out` exports the
draft and prints the draft hash with the preview and submit commands. Use
`--preview` to check the diff before submitting. Use `--accept` only for a
draft you have checked, or submit corrected UTF-8 text. A failed page can be
transcribed with `--text-file`. See the [four-page benchmark](../../docs/PROBABILITY_WORKFLOW_ERROR_REPORT.md#2-tesseract-lost-prose-and-formulas-on-handwriting)
for the remaining math and layout errors.

## Runtime dependencies

`kc init` remains offline and does not require extraction tools. PDF extraction
uses `pdftoppm` and `pdftotext` on `PATH`. Tesseract requires its executable
and language data. Apple Vision ships with macOS and requires access to the
system's local recognition service, which restrictive sandboxes may deny.
Missing or failing tools can produce exit code 4 and a failed
`extraction_runs` record. When rendering succeeds but OCR fails, the page image
and an explicit failed page row are retained for later review, a `--force`
retry, or `--retry-failed`, which rechecks only failed pages from their
retained images (OCR first, then blank detection if OCR finds no text, as in a
normal extraction) and keeps every other page. The CLI and run record include
the first failed page's safe diagnostic for a fresh attempt. Pages that attempted OCR retain method `ocr`, including
after correction. The retained image path contains the immutable extraction
run ID, whose `extraction_runs.ocr_provider` column identifies the engine.

Every Poppler and Tesseract child process has a time limit, so a stuck program
cannot hang extraction. When a limit passes, kc kills the program with SIGKILL:

| Program | Limit | When it times out |
| --- | --- | --- |
| `pdftoppm` | 1800 s for the whole PDF | Extraction fails with exit 4: "Poppler page rendering (pdftoppm) timed out after 1800 s". It renders every page in one run, so no page can be kept. |
| `pdftotext` | 120 s per page | The page has no native text and goes to OCR, as when `pdftotext` fails. |
| `tesseract` | 120 s per page | That page is stored as `failed`, with "Tesseract OCR timed out after 120 s" as its OCR error; the other pages continue. |

The limits are `default_render_command_timeout` and
`default_page_command_timeout` in `adapters.hpp`. Apple Vision runs inside the
kc process, not as a child process, and has no time limit. Timeouts don't change
recognition, so they don't affect the formula benchmark.

Both PDF and OCR integrations are interfaces. Tests inject deterministic local
adapters and command runners without contacting external services.

## Integrity and concurrency

Source bytes, cached text, and images must match their recorded SHA-256 values.
PDF adapters read a verified private source snapshot. Each attempt owns unique
images and publishes only if its page snapshot/revisions remain current under
the SQLite write lock. Corrections and captured proposal context cannot be
silently overwritten. All text boundaries require UTF-8 without embedded NULs.
See [task-six rules and verification](../../docs/EXTRACTION_INTEGRITY.md) for
canonical path ownership, migration 004, image repair, and two-process races.

## Task 8 review contract

Preview and apply use the same pure renderer. Approval binds exact before/after
bytes, metadata, source evidence, destination, and collision consent with the
inspected SHA-256 token. Any changed rendering requires renewed approval.
Referenced extraction pages are retained; corrections/forced retries publish
new current identities rather than rewriting citation history.
See [exact previews and provenance-preserving review](../../docs/REVIEW_EXPERIENCE.md).

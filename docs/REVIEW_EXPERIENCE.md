# Exact previews and provenance-preserving review

Task 8 verification: October 13, 2026. Native target: macOS arm64.

## Inspect and approve the actual article

```bash
kc init  # upgrades existing projects through migration 006
kc proposal show PROPOSAL_ID
kc proposal approve PROPOSAL_ID --preview PREVIEW_SHA256
kc apply PROPOSAL_ID
```

`proposal show` includes the destination, exact complete proposed Markdown,
a current-versus-proposed unified diff, validation issues, and every citation's
source evidence. The human output prints a copyable approval command containing
the exact preview token and quoted project path, including when `--project`
selects a project outside the current directory. `proposal preview` provides the
same rendering/diff without the longer proposal/evidence listing. It also
reports malformed stored proposals that cannot be parsed for `proposal show`.

A pure renderer (`libs/vault/src/rendering.cpp`) consumes structured content,
source metadata, the stable article ID, and optional current article bytes. It
has no filesystem or database access. Shared read-only preparation resolves
identity, ownership, current bytes, normalized citations, retained source/image
hashes, and all captured model evidence. Preview and apply call that same
preparation and renderer; apply has no second formatting implementation.

The preview includes actual quoted YAML, user-owned aliases, title, managed
markers, escaped prose, relationships, version-specific source links, PDF page
fragments, and generated footnotes. Existing frontmatter and text outside the
markers appear unchanged in both the rendered article and diff. Create IDs
are deterministic (`art_` plus the proposal's canonical ULID), so inspection
and apply display/write the same metadata without reserving an ID in SQLite.
Previously applied IDs retain their existing identity.

Preview uses a read-only SQLite connection and never creates a database, copies
sources, makes backups, changes review state, or edits an article. It can inspect
an untracked collision without overwriting it. The diff includes additions,
removals, unchanged context, CRLF bytes, and final-newline differences. Its
comparison matrix is capped at four million cells; larger changed middles use
an exact, potentially non-minimal replacement hunk rather than allocating
unbounded quadratic memory.

## Approval binding and changed previews

Approval requires the `--preview` token printed by show/preview. The SHA-256
binds the proposal ID, stable article ID, destination, configuration, exact
before/after bytes, all frozen/cited evidence revisions and digests, and collision
consent. Approval rebuilds and validates the preview in its SQLite transaction;
a missing or changed token fails with exit 5 without approving or writing.
Apply rebuilds and validates it again, then requires the persisted approval
token to match before making any source copy, backup, article, audit, or FTS
change. An old manually marked approval without a token is insufficient.

Changes to source labels/footnote paths, metadata/aliases, configuration,
destination collisions, or article bytes require renewed review. A managed
edit also triggers task 7's stricter approved-base check. Unrelated user additions
remain intact, but **edits after approval require a fresh preview and approval**
of the complete article. This strengthens task 7's managed-base protection;
no failed attempt overwrites those new user bytes.

```bash
kc proposal revoke PROPOSAL_ID
kc proposal show PROPOSAL_ID
kc proposal approve PROPOSAL_ID --preview NEW_PREVIEW_SHA256
kc apply PROPOSAL_ID
```

A token is a content/revision binding, not an authentication secret. It proves
which deterministic rendering was approved; it does not prove semantic
entailment, correctness, or that a human actually read every line. Task 9 now supplies native displaced-byte verification, durable crash recovery,
and reviewed historical restore; see [apply recovery](APPLY_RECOVERY.md).

## Batch approval

`kc proposal preview --all-pending` shows every pending proposal's preview and
one batch token: a SHA-256 over each proposal ID and its preview token.
`kc proposal approve --all-pending --preview BATCH_SHA256` rebuilds every
preview in one write transaction and approves all of them, or none if anything
was added, removed, or changed. Each proposal records its own preview token, so
apply checks it exactly as above. Batches never carry
`--allow-overwrite-user-file`; collisions are excluded. See
[bulk concepts](BULK_CONCEPTS.md).

## Untracked collisions and validation diagnostics

For a deliberate replacement of an untracked user file, inspect the full
removal/replacement diff first:

```bash
kc proposal show PROPOSAL_ID --allow-overwrite-user-file
kc proposal approve PROPOSAL_ID --preview PREVIEW_SHA256 --allow-overwrite-user-file
kc apply PROPOSAL_ID --allow-overwrite-user-file
```

The consent must match at all three stages; an apply-only override cannot
bypass an earlier preview/approval. The displaced bytes are backed up by the
existing writer. The normal collision preview still shows destination,
`before`, `after`, and diff, with `valid: false` and a blocking issue. Empty
untracked files are collisions too.

`proposal show --json` adds `result.preview`. `proposal preview --json` returns
that same object in `result.preview`; invalid previews return exit 5, `ok: false`,
a `validation_failed` error, and the inspectable preview result together.
Missing proposal IDs retain the ordinary resource-not-found error. Existing
article bytes must be UTF-8 without NULs; invalid bytes produce a validation
issue and a digest with `before: null`, rather than a fabricated decoded
preview or a JSON serialization failure. Those original bytes remain untouched.

| Preview field | Meaning |
| --- | --- |
| `proposal_id`, `article_id`, `destination` | Exact proposal/identity and project-relative article path. |
| `valid` | Whether the current rendering can be approved. |
| `untracked_collision` | Whether existing destination bytes belong to an untracked file. |
| `allow_overwrite_user_file` | Consent used to construct this preview. |
| `before`, `after` | Exact UTF-8 article bytes; null denotes absence/unavailable rendering. |
| `before_sha256`, `after_sha256` | Byte digests when content is available, including a digest for invalid existing encoding. |
| `diff` | Complete line-oriented unified diff. |
| `preview_sha256` | Token binding the rendering and inspected inputs. |
| `matches_approval` | True/false if approval exists; null if none or validation failed before comparison. |
| `issues` | Blocking validation paths/messages. |

A rejected/superseded/applied proposal remains available for historical
inspection, but its preview is not approvable. Malformed payloads, unsafe paths,
invalid YAML/markers, changed bases, corrupt/missing sources/images, unreviewed
cited pages, mismatched normalized citations, and stale captured evidence are
reported before approval, as is unsafe inline math. The renderer follows the
[Markdown content policy](MARKDOWN_METADATA.md#generated-content-policy);
model/source text cannot supply its own footnotes or ownership.

## Inspect, open, accept, and correct extraction text

```bash
kc review extraction SOURCE_ID --page 3 --open-image
kc review extraction SOURCE_ID --page 3 --accept
kc review extraction SOURCE_ID --page 3 --text-file corrected-page.txt
```

`--open-image` resolves and verifies the selected image's containment/digest,
opens that exact inspected image in the native default viewer, and prints the
same inspected text/status snapshot in the terminal beside it. Later current
pointer changes cannot pair a different image with that text. It uses a direct argument vector (no shell): `/usr/bin/open`
on macOS, `xdg-open` on Linux, and Explorer on Windows. Native verification is
macOS only; the other platform branches are not advertised as tested targets.
The source/image path is not reconstructed by the user. Human output shows an
absolute image path and a copyable command with the quoted project root.
JSON page records retain `image_path` and add `image_absolute_path` and
`open_image_command`; `result.opened_image` reports the launched image or null.
Pages without images and failed viewer launches return explicit diagnostics.

`--accept` requires `--page` and excludes text replacement options. It records
“reviewed, text unchanged,” preserving every text byte, with a monotonic evidence
revision. Repeated acceptance of already-reviewed unchanged text is idempotent.
It refuses failed/empty extraction text. Acceptance binds the page ID and text
hash inspected by the service so a concurrent correction is not accidentally
accepted. Text replacement still supports visible UTF-8 without NULs.

## Correct an OCR draft against its page

Exporting, previewing, and submitting form one loop bound to the draft the
reviewer actually compared with the image:

```bash
kc review extraction SOURCE_ID --page 14 --draft-out page-14.txt --open-image
# Edit page-14.txt beside the opened image.
kc review extraction SOURCE_ID --page 14 --text-file page-14.txt \
  --expect-text-sha256 DRAFT_SHA256 --preview
kc review extraction SOURCE_ID --page 14 --text-file page-14.txt \
  --expect-text-sha256 DRAFT_SHA256
```

`--draft-out` writes the current page text byte-for-byte, so an unedited file
previews as unchanged. It never replaces an existing file, because that file may
hold unsubmitted edits. Its output prints the draft SHA-256 and copyable
preview, submit, and accept-unchanged commands. JSON adds `result.draft` with
`path`, `text_sha256`, and `commands`.

`--preview` requires `--text` or `--text-file` and applies the same text
validation as submission. It shows the page status and whether compilation can
use it now, the extraction method and image that a submission keeps, and a
unified diff from draft to correction. It also says whether the submission would
create a new page identity because the draft is cited. It records nothing: the
page keeps its status, text, and evidence revision, and unreviewed OCR stays
excluded from compilation. JSON adds `result.correction_preview` with
`page_id`, `page_number`, `text_status`, `extraction_method`,
`draft_text_sha256`, `corrected_text_sha256`, `unchanged`, `diff`,
`creates_new_page_identity`, `compile_eligible_now`,
`text_status_after_submit` (always `reviewed`),
`compile_eligible_after_submit`, and `submit_command` when a file was used.

`--expect-text-sha256` is accepted with `--preview`, `--text`, `--text-file`,
and `--accept`. If extraction or another correction changed the page after
export, the command fails with exit 3 and `invalid_state`, without changing
the page. Export the draft again and redo the comparison. The same response
appears if an already submitted command is repeated, because the page's
current hash is now the correction's. Submission keeps the page number,
extraction method, OCR override, image, and image hash, and marks the text
`reviewed`. The preview compares text only. It does not render mathematics or
assess whether a correction matches the image.

## Correct many pages in a batch

```bash
kc review extraction SOURCE_ID --export-dir notes-review
# Edit each page-NNNN.txt beside its page-NNNN.png.
kc review extraction SOURCE_ID --submit-dir notes-review
```

`--export-dir` writes the text and image of every page that needs review,
including failed pages, whose text files start empty. Pages with `blank` status
are left out. The folder must be new or empty, so
unsubmitted edits are never replaced. `manifest.json` records each draft's page
ID and text hash; leave it in place. Exporting changes no review state.

`--submit-dir` submits each edited page through the single-page correction
path. You can submit after any number of edits and run it again later:

- An unedited page stays pending. Changes an editor makes by only saving the
  file (line endings, whitespace at the end) do not count as edits.
- `--accept-unchanged` also accepts unedited drafts as they are. This makes
  uncorrected OCR eligible for compilation. Pages with an empty draft still stay pending.
- A page that changed after export, or whose file is missing, blank after an
  edit, or not UTF-8, is refused and reported. The other pages still submit.
- After a page is submitted, further edits to its file are refused. Correct
  that page with `--page N --text-file`.
- A folder from another source or an older source revision is refused.

### Let a local model suggest corrections

```bash
kc review extraction SOURCE_ID --export-dir notes-review
kc review extraction SOURCE_ID --suggest-dir notes-review
# Open notes-review/review.html and compare each page with its suggestion.
kc review extraction SOURCE_ID --submit-dir notes-review --accept-suggestions 14,16
```

`--suggest-dir` sends each page image and its OCR draft to an Ollama vision
model on the server configured in `kc.json`, and writes the transcription to
`page-NNNN.suggested.txt`. The draft file is not touched and no review state
changes, so suggested pages stay out of compilation until you accept them.

**Compare every page before accepting it.** The model is told to copy mistakes,
but it still sometimes replaces what you wrote with what a textbook would say,
such as `P(A_1|A_2)` with `P(A_2|A_1)`. The result reads well, so the error is
easy to miss.

`review.html` in the same folder shows each page image beside its suggestion.
It is a local file that loads nothing from the network, and every run rewrites
it. It highlights lines to check first, each with the reason and what OCR read
there:

- **A number or sign OCR did not read.** The line has a digit or a comparison
  sign (`<`, `>`, `≤`, `≥`, `≠`) that the OCR draft does not have at that
  place. OCR garbles words but rarely invents a number.
- **Symbols in the other order.** Two symbols around a separator whose order
  matters, such as `|` or `-`, fit what OCR read better when swapped. This
  catches the `P(A_1|A_2)` swap above. Pairs around commas, `\cap`, or `+` are
  not checked, because their order does not change the meaning.
- **A word OCR read nothing like.** A word of four or more letters, outside
  math, has nothing similar where OCR read that line.
- **A line that may be missing.** OCR read a line of several words, and almost
  none of them appear in the suggestion around that place. The OCR line is shown
  after the suggestion line it would follow.

The terminal prints the count for each new page, and JSON lists the lines.

- A highlighted line is often correct, because OCR also misses numbers and
  garbles words badly enough to match nothing. On a 58-page Goodnotes export
  about a quarter of the lines are highlighted.
- A line without a highlight can still be wrong. Small changes to words and
  symbols, a wrong `1`, and missing lines that OCR also garbled are not
  detected. OCR loses the `1` in most fractions, so checking it would highlight
  far more correct lines.
- A page with far more text than a handwritten page can hold, such as when the
  model repeats itself, is compared only in part. Very long lines are then
  checked for numbers and signs only. Above 64 KiB of text, or with too many
  lines, the page is not compared at all. `review.html` and the terminal say so,
  because no highlights on such a page does not mean it is correct.
- To check a folder from an earlier version, run `--suggest-dir` on it again.
  Pages that already have a suggestion do not use the model.

- The model is `providers.llm.ollama.vision_model` in `kc.json`, by default
  `qwen3.8:27b`. `--suggest-model NAME` overrides it for one run. The compile
  model (`providers.llm.ollama.model`) is not used. `kc doctor` warns when the
  vision model is not pulled.
- `kc status` follows this folder: after `--export-dir` it prints the
  `--suggest-dir` command for a handwritten source, then the `--submit-dir`
  command, and `kc compile` once every page is submitted.
- Pages run one at a time, and each result is saved when it finishes. Run the
  command again after an interruption or failure to fill in missing pages.
- Reviewed pages, drafts you edited, and existing suggestions are skipped.
  Delete a `.suggested.txt` file to generate it again.
- A page with nothing on it is reported as `blank` and not sent to the model.
- A suggestion that is only `[illegible]` cannot be accepted. If the page has
  writing, type it into `page-NNNN.txt`.
- After two model failures in a row, the remaining pages are not attempted.
- To use a suggestion with changes, copy it into `page-NNNN.txt` and edit it
  there. A suggestion file that changed after it was generated is refused.
- A page with both your edits and `--accept-suggestions` is refused.
- `--submit-dir` still submits your edited pages in the same command.

`manifest.json` records each suggestion's model, prompt version, and text hash.
See the [formula benchmark](benchmarks/FORMULA_OCR.md#reference-runs) for its
accuracy.

## Corrections after citation and retained history

Current pages are selected by `source_pages.is_current`. Migration 006 preserves
all existing row IDs, page IDs, text/status/revisions/digests, source versions,
images, proposal evidence, and citation relationships. It replaces the old
unique version/page constraint with a unique index for current rows and adds
`supersedes_page_id` lineage.

An uncited current page may be corrected in place with a new revision/hash.
A page referenced by any proposal citation or captured model context, including
rejected/superseded work, stays immutable: correction creates a new current page
identity linked to its predecessor, sharing the same immutable source version
and verified image. The old row/text/status/hash/offsets remain unchanged.
The result reports `previous_page_id` (null for an in-place correction).

Forced extraction follows the same rule. If current pages are referenced, the
attempt uses new identities and private per-run images, retires the old current
pointers, and publishes new current rows transactionally. Historical images and
citations remain intact, including after a shorter retry. Uncited retries
continue to preserve their stable IDs. Snapshot checks and the SQLite write lock
protect concurrent extraction/correction/generation; an uncited attempt that
becomes cited during its adapters must retry with new identities. New generation
uses only current pages of active/latest source versions. Accumulation can still
retain historical page IDs and exact citations.

For a mistake discovered during review, reject/revoke unused work before
correcting and recompiling it. Existing proposal history remains inspectable;
correction does not silently rewrite an old proposal or applied article. If an
applied claim needs replacement, compile an explicit regeneration and review
its removals, as documented in task 7.

## Review transitions

```text
pending --approve exact preview--> approved --apply--> applied
approved --revoke---------------> pending
pending/approved --reject-------> rejected
pending/approved --new compile--> superseded
```

Revocation clears the captured approval and review timestamp/reason; rejection
records the optional reason and clears any unused approval. Both transitions
run in SQLite transactions and never write the vault. Applied, rejected, and
superseded work cannot be revoked or rejected again. Approval/apply remain
separate actions.

## Verification and reproduction

```bash
cmake --build --preset dev -j 4
ctest --preset dev --output-on-failure -j 4
cmake --build --preset sanitized -j 4
ctest --preset sanitized --output-on-failure -j 4
cmake --build --preset release -j 4
python3 tests/cli/review_experience_smoke.py --kc build/release/apps/kc/kc
python3 tests/cli/accumulated_updates_smoke.py --kc build/release/apps/kc/kc
```

The focused `[review-preview]` C++ regressions cover exact create/update
preview-versus-applied bytes and FTS, no-write preview/approval, deletion diffs,
empty/nonempty collisions and consent, invalid payload/citations/evidence/YAML,
changed user metadata/notes/source labels/configuration, approval revoke/reject,
OCR acceptance/idempotency, verified viewer argv with spaces, historical
correction/new selection after rejection, frozen uncited context, forced
extraction with retained old images, bounded diff behavior, and migration/FK
preservation. Existing two-process extraction/correction/compile tests remain
part of the full suites.

The standalone smoke uses Python standard libraries, disposable notes, a valid
one-pixel PNG, synthetic OCR status, and a loopback-only deterministic model
server. It exercises the actual CLI/curl path for inspect/accept/correct,
rejected citation history, a collision, exact preview approval/application,
regeneration deletion diff, revocation/rejection, stale approval, validation
JSON, and preserved user additions. The native viewer boundary is checked by
an injected C++ runner so tests do not launch the user's GUI applications.
The loopback test requires permission to bind its local socket in a sandbox.

On October 13, 2026, development and ASan/UBSan (warnings-as-errors) suites
each passed **146/146 tests**. Development, sanitized, and release builds passed,
as did both standalone CLI smoke tests against the release executable. Task 8
of the former release plan (Git history) records these final results and completed conditions.
These are deterministic correctness tests, not real OCR/model quality or
interactive Obsidian measurements. No other finish task is completed here.

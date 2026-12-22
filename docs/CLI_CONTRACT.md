# CLI Contract

The executable name is `kc` (Knowledge Compiler). Commands use human-readable
output by default and support `--json` for scripts and the future local UI.

Printed hints and next-step commands start with a bare `kc`, so it must be on
PATH. `cmake --install BUILD_DIR --prefix PREFIX` installs `PREFIX/bin/kc` and
`PREFIX/share/kc/migrations/*.sql`; the README uses `~/.local`. The executable
locates migrations from its own resolved path (not `argv[0]`), so it works when
started through PATH or a symlink. A development build without that installed
directory falls back to the source tree's `migrations/`.

Every command accepts:

```text
--project PATH     Project root; defaults to current directory or nearest parent with kc.json
--json             Emit one JSON document to stdout
--quiet            Suppress progress output
```

## Commands

| Command | Arguments | Behavior |
| --- | --- | --- |
| `kc init` | `--vault PATH` | Create config, state directory, database, and initial migration. |
| `kc doctor` | none | Check config, writable paths, SQLite and schema version, Poppler, OCR engines, the configured compile and suggestion models, and pending recovery. |
| `kc status` | none | List each source and ID with its ready, pending-review, failed, and blank page counts and its next command, then open proposals, articles, and pending recovery. |
| `kc import` | `FILE... [--source SOURCE_ID] [--handwritten]` | Create new logical sources, or explicitly revise one source with exactly one file; retain immutable bytes. |
| `kc extract` | `SOURCE_ID [--force] [--require-review \| --review-page N ...] [--ocr-all \| --ocr-page N ...]` | Extract PDF pages with optional page-level review and OCR overrides. |
| `kc extract` | `SOURCE_ID --retry-failed` | Recheck only the failed pages of an extracted source; every other page, reviewed or not, is kept. Excludes `--force` and the overrides. |
| `kc review extraction` | `SOURCE_ID [--page N] [--text TEXT \| --text-file PATH \| --accept \| --draft-out PATH] [--preview] [--expect-text-sha256 SHA256] [--open-image]` | Inspect current image/text/status; export a draft, preview a correction's diff, accept unchanged, or correct text. Cited corrections retain old identities. Every option except listing requires `--page`. |
| `kc review extraction` | `SOURCE_ID --export-dir PATH \| --submit-dir PATH [--accept-unchanged] [--accept-suggestions N,N]` | Export every page needing review to a folder, or submit its edited files and checked suggestions. Excludes `--page`. |
| `kc review extraction` | `SOURCE_ID --suggest-dir PATH [--suggest-model NAME]` | Write a local vision model's transcription beside each exported draft, and `review.html` to compare them with the pages. The model is `providers.llm.ollama.vision_model` in `kc.json` unless `--suggest-model` names another. Changes no review state. |
| `kc concepts` | `SOURCE_ID [--out FILE]` | Ask the model which concepts the source's reviewed pages cover, merge them by concept identity, and mark each `create`, `update`, or `already_open`. Writes only model-run audit rows; `--out` writes an editable concept list to a new file. |
| `kc compile` | `--concept TITLE [--source SOURCE_ID...] [--regenerate]` | Select new evidence and create a validated pending proposal; updates accumulate by default. `--regenerate` explicitly proposes replacement of an existing article. |
| `kc compile` | `--all-from SOURCE_ID \| --concepts-file FILE` | Create one pending proposal per discovered or listed concept, each from its own pages. Skips concepts with open proposals. |
| `kc proposal list` | `[--status STATUS]` | List proposals. |
| `kc proposal show` | `PROPOSAL_ID [--allow-overwrite-user-file]` | Show exact Markdown/diff, destination/collisions/validation, citations, and preview token. |
| `kc proposal preview` | `PROPOSAL_ID [--allow-overwrite-user-file]` | Focused read-only rendering/diff, including invalid stored-state diagnostics. |
| `kc proposal preview` | `--all-pending [--review-file PATH]` | Preview every pending proposal together and print one batch token; invalid ones are listed as excluded. |
| `kc proposal approve` | `PROPOSAL_ID --preview SHA256 [--allow-overwrite-user-file]` | Approve the exact inspected valid rendering; no vault write. |
| `kc proposal approve` | `--all-pending --preview BATCH_SHA256` | Approve exactly the previewed batch in one transaction, or nothing; no vault write. |
| `kc proposal revoke` | `PROPOSAL_ID` | Return an unused approval to pending; no vault write. |
| `kc proposal reject` | `PROPOSAL_ID [--reason TEXT]` | Reject pending or unused approved work; no vault write. |
| `kc apply` | `PROPOSAL_ID [--allow-overwrite-user-file]` | Atomically write an approved proposal and update citations/search. The flag is required to replace an untracked colliding file. |
| `kc apply` | `--all-approved` | Apply every approved proposal in order, each atomically on its own; stop at the first failure. |
| `kc search` | `QUERY [--limit N]` | Search article title, aliases, and readable body text (no frontmatter or Markdown escapes) using local FTS5. Run `kc init` once to convert entries indexed by older releases (migration 012). |
| `kc vault check` | none | Read-only: report missing, moved, or duplicated articles, changed frontmatter or managed sections, stale search, broken source copies, and source-copy disk use. |
| `kc vault reindex` | none | Rebuild search from the current article files, and record articles moved inside the vault. Writes no Markdown. |
| `kc open` | `ARTICLE_ID` | Deferred platform integration to open a vault article in Obsidian. |
| `kc serve` | `[--port PORT]` | Deferred loopback review/search UI server. |

## MVP workflow

```bash
kc init --vault ./vault
kc import "./Probability Notes Week 8.pdf"
kc extract src_01j...
kc review extraction src_01j...
kc review extraction src_01j... --page 3 --draft-out page-3.txt --open-image
kc review extraction src_01j... --page 3 --text-file page-3.txt --expect-text-sha256 DRAFT_SHA256 --preview
kc review extraction src_01j... --page 3 --text-file page-3.txt --expect-text-sha256 DRAFT_SHA256
kc compile --concept "Markov Chains"
kc proposal show prp_01j...
kc proposal approve prp_01j... --preview PREVIEW_SHA256
kc apply prp_01j...
kc search "markov chains"

# The same workflow applies without code/config changes in other domains.
kc compile --concept "Cellular Respiration" --source src_01j...
kc compile --concept "The French Revolution"
```

## Bulk concepts

`kc concepts`, `compile --all-from`/`--concepts-file`, `proposal preview
--all-pending`, `proposal approve --all-pending`, and `apply --all-approved`
turn a reviewed source into articles with one deliberate approval. A command
given neither its ID nor its bulk mode fails with exit 2 and code
`invalid_arguments`. The bulk modes exclude `--allow-overwrite-user-file`.
Batch commands report each item and, when any item fails, set `ok` false with
code `batch_incomplete` and the highest per-item exit code. Bulk compile and
discovery are pinned to one source version; if the source gets a new revision
meanwhile they stop with exit 3 and code `stale_concept_list`, and no proposal
uses the new version. A batch approval
token binds the exact set of previews; each proposal still records and is
applied against its own preview token, and each article is applied atomically
on its own. See [bulk concepts](BULK_CONCEPTS.md) for the concept-list format,
JSON results, and recovery behavior.

## Concept identity

Compile normalizes horizontal whitespace and Unicode NFC, resolves concepts
with full locale-independent case folding, and preserves an applied page's
display title, slug, and filename. Approval/apply and exact search use those
same rules. Distinct titles sharing a slug (e.g. `A-B` and `A B`) and unsafe
portable filenames fail with `invalid_concept` before calling the model.
Non-English word/phrase matching supports Unicode case and normalization;
unsegmented text, inflection, and implicit concepts may require `--source`.
See [concept identity](CONCEPT_IDENTITY.md) for precise rules and legacy behavior.

## Source imports and revisions

`kc import FILE...` creates a distinct logical source for **every input**.
Use `kc import --source SOURCE_ID FILE` to revise one active source, including
a renamed/moved file. The source kind must match; display metadata stays stable.
Repeating current bytes is idempotent. Returning to historical bytes creates a
new latest version. Identical bytes share retained storage across identities.
Run `kc init` to upgrade existing projects before using these rules.

`--handwritten` marks PDF sources as handwriting; other file kinds fail with
exit 2. Extraction then uses Apple Vision on every page and holds each for
review, without `--ocr-all`, `--require-review`, or a `kc.json` change. Where
Apple Vision is unavailable, it fails with exit 4 and does not fall back. The
setting covers later revisions and cannot be cleared. To mark an existing
source, run `kc import --source SOURCE_ID --handwritten FILE` with the same
file. Its extracted native pages are held from compilation at once, and
`kc extract --force` is needed unless every page already used `--ocr-all`.

Import never marks a source handwritten by itself, but it warns on stderr when
a PDF that is not marked names a handwriting app as its producer or creator:
Goodnotes, Notability, Noteshelf, and similar apps, or iOS's
`iOS ... Quartz PDFContext`, which those apps use to export. The warning
prints the `kc import --handwritten --source SOURCE_ID FILE` command that marks
it. It is only a hint: typed PDFs exported from an iPad have the same
producer, and metadata stored in a compressed object stream is not read.
`--quiet` suppresses it.

Successful JSON import entries include `handwritten`, `outcome` (`new_source`, `new_revision`,
or `unchanged`), `source_created`, `version_created`, `deduplicated` (retained
bytes reused), `restored` (historical bytes activated in a new revision), and
`handwriting_app_producer` (the producer or creator that triggered the warning
above, or `null`). `deduplicated` can be true while `version_created` is true.

A batch processes every file in argument order and commits each independently.
Its JSON envelope always includes `result.sources` (successes), `result.files`
(ordered input paths with `ok` and either `result` or `error`), and
`result.partial_success`. If any file fails, top-level `ok` is false and an
`error` accompanies the durable successes: `partial_import` for mixed results,
`import_failed` if all failed. The exit code is the highest per-file failure
code: 6 for state/internal failures, 3 for unavailable files, 2 for invalid
inputs. Human output prints successful identities to stdout and failures to
stderr, including when `--quiet` suppresses successful output.

[Source identity rules](SOURCE_IDENTITY.md) document renames, revisions,
activation, shared files, and complete batch examples.

## Project status and health checks

`kc status` is read-only and never runs recovery. For each active source it
reports the latest version only: the current page identities of that version,
counted as `ready` (compile may cite them), `pending_review` (the same rule
compile uses, so flagged native pages count), `failed`, and `blank` (nothing on
the page, so nothing to do). A new revision with
no extraction shows `extraction_status: null` and zero pages.

Each source has a `next:` command that follows the review loop:

1. `kc extract SOURCE_ID` when the latest version is not extracted.
2. `kc review extraction SOURCE_ID --export-dir DIR` when pages are pending
   review or failed and no exported folder holds them.
3. `--suggest-dir FOLDER` for a handwritten source whose exported folder still
   has pages without a model suggestion.
4. `--submit-dir FOLDER` when the exported folder holds pages that are still
   pending. Exporting into that folder again is refused, because it may hold
   unsubmitted edits.
5. `kc compile --concept "TOPIC" --source SOURCE_ID` once no page waits for
   review.

`kc review extraction --export-dir` records its folder in the cache
(`review-exports/SOURCE_ID.json`). Status only offers that folder while its
manifest belongs to the latest version and lists a page that is still the
current, unreviewed one; a moved or deleted folder sends you back to step 2.
Sources with failed pages also print
`kc extract SOURCE_ID --retry-failed`. Proposals print `kc proposal show`
(pending) or `kc apply` (approved).

JSON `result` holds `sources`, `proposals` (counts by state plus `open`),
`articles`, and `recovery` (`interrupted_operations`, `running_extractions`).
Each source also has `next_command` (the `next:` command, or `null`) and
`review_folder` (`directory`, `pending_pages`, and
`pages_without_suggestion`, or `null`). It exits 2 outside a project and 6 if
the state database cannot be read.

`kc doctor` runs every check in order, and one failure never hides later
checks: `config`, `paths`, `sqlite`, `schema`, `poppler`, `ocr`,
`handwriting_ocr`, `model`, `vision_model`, and `recovery`. Each has an `outcome` (`ok`,
`warning`, `failed`, or `skipped`), a `detail`, and a `hint` with the fix, or
`null`. Outside a project, `config` fails, the state checks are skipped, and the
tool checks use the default settings. The model check asks Ollama's `/api/show`
for the configured model with a 5 s timeout, without loading it. The
`vision_model` check asks the same about `providers.llm.ollama.vision_model`
(default `qwen3.8:27b`), the model `--suggest-dir` uses. Suggestions are
optional, so a missing vision model is a warning whose hint is
`ollama pull MODEL` or changing that key; it is skipped when Ollama cannot be
reached or the provider is not `ollama`. Interrupted work is a warning,
because the next state-changing command recovers it. The
exit code is the highest failure: 2 for project problems (configuration,
paths, schema version), 4 for external tools or the model, and 6 for an
unreadable database. When any check fails, JSON includes both `result.checks`
and an `error` with code `checks_failed`.

## Vault check and search reindex

`kc vault check` and `kc vault reindex` handle articles edited or moved in
Obsidian. Both open the state database like other commands, so interrupted
applies are recovered first, and neither writes Markdown or source files.
[Source copies and vault maintenance](VAULT_MAINTENANCE.md) lists every issue
code and the JSON shapes.

`vault check` JSON `result` holds `articles_checked`, `errors`, `warnings`,
`issues` (each with `code`, `severity` of `error`, `warning`, or `info`,
`article_id`, `title`, `path`, `message`, and `fix`), and `source_copies`
(`directory`, `files`, `bytes`, `unlinked`). It exits 0 when there are no
errors and 5 with code `checks_failed` otherwise. Warnings such as
`search_stale` and `article_moved` don't fail it.

`vault reindex` replaces each article's search entry with its current
readable body (the same conversion apply uses, without frontmatter) and
frontmatter aliases in one transaction; `vault check` reports `search_stale`
when the stored entry differs from that. An article whose file is missing but
whose `article_id` appears in exactly one other Markdown file in the vault is
recorded at that path, after apply's destination checks. JSON `result` holds
`reindexed`, `moved` (`article_id`, `from`, `to`), and `skipped` (issues). It
exits 0, or 5 with code `reindex_incomplete` if any article was skipped and
kept its previous entry. Outside a project both exit 2.

Article footnotes link to source copies named
`<display name> (<12 hex digits of SHA-256>).<ext>`; legacy `SRC-VER.<ext>`
copies keep being used where they exist.

## Output and exit behavior

- Standard output is result data. Progress and diagnostics go to standard error.
- `--json` emits one object with `ok`, `command`, and either `result` or
  `error`; no progress text may appear on standard output. Failed import batches
  include both `result` and `error` to retain per-file outcomes. Invalid proposal
  previews also retain their inspectable result alongside the error.
- Exit `0`: completed successfully. `kc --help` and `kc --version` (and
  `--help` on any subcommand) print to standard output and exit 0.
- Exit `2`: invalid command arguments or invalid project configuration.
- Exit `3`: a requested resource does not exist or cannot be used in its current
  state, such as applying a rejected proposal.
- Exit `4`: an external adapter failed, such as OCR, PDF extraction, or model
  service.
- Exit `5`: validation failed; no vault write occurs.
- Exit `6`: an unexpected internal error; write a redacted diagnostic log.

## State transitions

```text
pending --approve exact preview--> approved --apply--> applied
approved --revoke----------------> pending
pending/approved --reject--------> rejected
pending/approved --newer proposal-------> superseded
pending (whole batch) --approve exact batch token--> approved (each with its own preview token)
```

`kc apply` must reject every status except `approved`. `kc compile` must never
modify the vault.

`kc proposal approve` changes review state only. `kc apply` copies cited
immutable sources before exposing their Markdown links, backs up an existing
article, and replaces only content between the configured managed markers. It
publishes article/citation/audit/FTS state after the atomic file replacement;
if that state transaction fails, it restores the pre-apply article bytes.

Extraction correction targets current pages of the latest source version.
Referenced text/images remain immutable: corrections and forced retries create
new current page identities linked to retained historical pages. `--accept`
records inspected text unchanged. `--open-image` launches the verified selected
image with direct argv while showing extracted text/status in the terminal.
`--draft-out PATH` writes the current text exactly to a new file and refuses to
replace an existing one. `--preview` with `--text` or `--text-file` returns
`result.correction_preview` (diff, draft and corrected hashes, method, and
whether a new page identity would be created) and changes no state.
`--expect-text-sha256` binds a preview, correction, or acceptance to the draft
the reviewer inspected; a changed draft fails with exit 3 (`invalid_state`).

`--submit-dir` handles each page on its own. JSON `result.pages` lists each
`page_number` and `outcome`: `corrected`, `accepted`, `suggestion_accepted`,
`already_reviewed`, `unedited`, or `failed` (with `error`). A page number in
`--accept-suggestions` without a suggestion fails with exit 2 before any page
is submitted. A suggestion that is only `[illegible]` fails for its page with
exit 2. If any page fails, top-level `ok` is
false with code `batch_incomplete`, other pages stay submitted, and the exit
code is the highest per-page code. Unedited pages are not a failure.

`--suggest-dir` reports progress on stderr. JSON `result` has the `model` and
`pages`, each with an `outcome`: `suggested`, `already_suggested`, `not_needed`,
`blank`, `not_attempted`, or `failed` (with an `error` message). A `blank` page
has nothing on it, so the model is not asked and the exit code is unaffected. `review_path` is the
side-by-side document, or null when no page has a suggestion. Each page with a
suggestion has `flags`: a one-based `line` of the suggestion and four lists,
any of which may be empty. `unmatched` has digits or comparison signs that the
OCR draft lacks there. `swapped` has symbol pairs, such as `A_2|A_1`, that OCR
read in the other order. `words` has words OCR read nothing like. `missing` has
OCR lines after this line that the suggestion seems to lack. Flags are hints and
do not affect the exit code or acceptance. Each such page also has `unchecked`,
which says what had too much text to compare. `page` is true if nothing was
compared, so `flags` is empty. `lines` has suggestion lines compared only for
digits and signs, and `ocr_lines` counts OCR lines not looked for in the
suggestion. An ordinary page has `false`, `[]`, and `0`. Text mode reports such
pages on stderr. If any page failed or
was not attempted, `ok` is false with code `batch_incomplete` and the exit code
is 4. Saved suggestions are kept.

Use `kc extract SOURCE_ID --require-review` for a PDF with a suspect text
layer, or repeat `--review-page N` to flag specific physical pages in a mixed
PDF. Extraction keeps the embedded text and rendered image available to the
reviewer. JSON extraction and review results include `extraction_method` and
`needs_review`. Compilation excludes flagged native text until the page is
accepted or corrected. Unflagged native pages remain eligible, and OCR text
continues to require review.

Repeat `--ocr-page N` or use `--ocr-all` to bypass the embedded layer on the
selected physical pages. The configured local provider runs on the retained
render's source image. A failed attempt keeps the image and failed page state.
If OCR finds no text and the image shows only its background, the page's
`text_status` is `blank`, which is not a failure and needs no review.
Extraction JSON includes the persisted `force_ocr` override on successful runs.

`kc extract SOURCE_ID --retry-failed` rechecks only the pages whose status is
`failed`, using their retained images. It makes the same decision as a normal
extraction: the source's OCR engine reads the page first, and any text it finds
makes the page pending review. Only when OCR fails or finds no text is the image
checked, and a page showing nothing but its background becomes `blank`. Every other page keeps its text, status,
review, and identity; rechecked pages keep their identity too. This repairs
pages that failed before the `blank` status existed (projects extracted before
migration 011) without `--force`. With no failed page nothing runs. Pages that
are still unreadable stay failed with exit 4, as in a normal extraction. JSON
extraction results include `retried_pages`.

Run `kc init` to upgrade an existing project, then add `--force` to apply the
override to an already extracted PDF. A forced extraction refreshes all pages,
including previously reviewed text, and preserves explicit review and OCR flags for
the same source version. Set the flags again when extracting a new revision.

Proposal show/preview/list are read-only; approval, revoke, and reject change
only review state. None writes a vault article. Approval/apply independently
rebuild and match the preview token; changed bytes/metadata/configuration or
consent require renewed review. Invalid `proposal preview --json` returns exit
5 with both an error and inspectable `result.preview` data. See the precise
[preview JSON, revision, and review workflow](REVIEW_EXPERIENCE.md).

## Article metadata and generated text

New articles omit inferred tags and use quoted YAML strings with `aliases: []`
when empty. Proposal aliases seed creation; subsequent frontmatter aliases are
user-owned, preserved on update, and read from the completed file for indexing.
Update proposal aliases are suggestions with no effect on existing metadata.
Invalid YAML/ambiguous aliases or changed compiler identity abort apply before
writing. Model text renders as readable literal text with validated inline
`$...$` math; the writer supplies links and citations.
Headings, relationships, and reserved markers are validated before proposals
enter review. See [Markdown metadata and rendering](MARKDOWN_METADATA.md).

## Links between articles

`kc compile` gives the model the titles and aliases of applied articles and of
pending or approved new concepts, and asks it to choose related concepts with
reasons and citations. Before the proposal is stored, the compiler resolves
near-miss titles to the exact known title, removes self-links, merges
duplicates, and adds known concepts named in a cited quote. Related concepts
render as a `[[Title]]` list, and the first mention of each in the generated
prose becomes a link. A related concept without an article is an unresolved
link that resolves when that concept is compiled. An article with no related
concepts has no "Related concepts" heading. See
[Links between articles](CONCEPT_IDENTITY.md#links-between-articles).

## Accumulated updates

Updates deterministically retain approved blocks, relationships, and historical
citations before adding new source-grounded content. `--source` filters new
model evidence; `--regenerate` deliberately proposes complete replacement and
review lists all removed and added claims. A compiler-owned base apply-run ID
and managed-region digest guard publication, approval, and apply. Manual notes
belong outside the markers; managed edits require restoration and fresh review.
See [update semantics, revision checks, and legacy recovery](ACCUMULATED_KNOWLEDGE.md)
for the exact reconciliation and review JSON contracts.

## Durable apply recovery and historical restore

Migration 007 (`kc init`) adds durable journal commit markers and exact
post-apply snapshots. Every project state open reconciles interrupted operations
before inspecting/applying work. External saves are checked before replacement,
against native exchanged bytes, and before SQLite publication; ambiguous
recovery retains current user bytes and reports the journal for review.

```bash
kc history [ARTICLE_ID]
kc restore APPLY_RUN_ID
kc restore APPLY_RUN_ID --preview EXACT_RESTORE_SHA256
kc recover
kc recover --keep-user-file
```

`history --json` returns `revisions` and `restores`, including the active
revision, snapshot availability and pre-restore backup. Restore without a token
is read-only inspection, returning exact `before`, `after`, `diff`, destination,
current/target IDs and `preview_sha256`. The executing form requires that exact
fresh token and restores Markdown, normalized citations, audit pointer and FTS
together; changes to current user bytes invalidate the token. It backs up any
replaced user content. Legacy applies without snapshots remain auditable but
cannot be regenerated as supposedly exact historical content.

`recover` returns reconciliation status and an inventory of retained unowned
backups/legacy temporaries/conflict archives. `--keep-user-file` is an explicit
conflict acknowledgement: preserve the current file, archive the interrupted
journal and binary kept/displaced bytes, retain recoverable sources/backups,
and leave database state at its last commit. It never approves or applies work.
Ordinary file and database errors use the existing error envelopes/exits.
Read [the recovery protocol and guarantees](APPLY_RECOVERY.md) before manually
editing recovery files or resolving a conflict.

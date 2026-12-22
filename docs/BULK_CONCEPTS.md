# Bulk concepts: discover, compile, approve, and apply many at once

Added December 22, 2026 for STATUS item P0 4.

Without this feature, you name every concept yourself and run `compile`,
`proposal show`, `proposal approve --preview TOKEN`, and `apply` once per
article. With it, you list a reviewed source's concepts, compile them all,
review them together, approve them once, and apply them in one command:

```bash
kc concepts SOURCE_ID --out concepts.json      # model lists concepts; nothing compiled
# edit concepts.json: delete the concepts you don't want
kc compile --concepts-file concepts.json       # one pending proposal per concept
kc proposal preview --all-pending --review-file review.md
# read review.md; reject anything you don't want, then preview again
kc proposal approve --all-pending --preview BATCH_SHA256
kc apply --all-approved
```

`kc compile --all-from SOURCE_ID` combines the first three steps when you don't
want to curate the list.

Human approval is still a separate, deliberate step. A batch approval binds
the exact set of previews you inspected, and each article is still applied
atomically, with its own journal, backup, and recovery.

## Discovery: `kc concepts SOURCE_ID [--out FILE]`

Discovery reads only the pages compile may use: current pages of the source's
latest version that need no review. Pages still waiting for review are listed
in `pending_review_pages` and are not sent to the model.

Pages are packed in order into windows of about 6,000 characters
(`discovery_window_chars`). A window never splits a page. Each window is one
request to the configured model, with the prompt version `concept-discovery-v1`
and a JSON schema whose `pages` items list only that window's page numbers.
The prompt includes the titles of existing articles and open proposals (at most
200), and asks the model to reuse one exactly when it names the same concept.

The reply is untrusted. It is parsed strictly: an object with only `concepts`,
each with only `title` (1–200 bytes) and `pages` (integers from the request).
A reply that breaks these rules makes its window `invalid_response`. Each
request records a `model_runs` row. A completed row stores the parsed titles
and page numbers; failed and invalid rows are redacted, as for proposals. A
failed window does not stop later windows.

The titles are then merged by the [concept identity](CONCEPT_IDENTITY.md)
rules alone:

| Model output | Result |
| --- | --- |
| `Markov Chains` and `markov  chains` | One concept, first spelling kept, pages unioned. |
| `Café` and `CAFE` + U+0301 | One concept. |
| `Bayes' Law` and `Bayes' Theorem` | Two concepts. There is no semantic merge. |
| `P(A|B)`, `Topic?`, `CON` | Skipped: not a portable title. |
| `A-B` then `A B` | `A-B` kept; `A B` skipped as a slug collision. Nothing is renamed. |

Each merged concept is resolved against the project exactly as compile
resolves it, and gets an `action`:

- `update`: an applied article has this identity. Its stored title is used.
- `already_open`: a pending or approved proposal (create or update) has this
  identity. Its ID is shown, and bulk compile leaves it alone.
- `create`: anything else.

A concept that compile would reject, such as a slug collision with an existing
article, is moved to `skipped` with the same message compile would print.

Discovery creates no proposals and never touches the vault. With `--out`, the
same JSON document printed by `--json` is written to a new file. An existing
file is never replaced, and the check runs before any model call.

### Concept list file

```json
{
  "kind": "kc-concept-list",
  "version": 1,
  "source_id": "src_…",
  "source_version_id": "ver_…",
  "model": "gemma3:12b",
  "complete": true,
  "eligible_page_count": 5,
  "pending_review_pages": [],
  "windows": [{"pages": [1, 2, 3, 4, 5], "model_run_id": "run_…", "status": "completed", "error": null}],
  "concepts": [{"title": "Sample Space", "action": "create", "article_id": null,
                "open_proposal_id": null, "pages": [1, 2, 3, 4, 5]}],
  "skipped": [{"title": "P(A|B)", "reason": "…", "pages": [1]}]
}
```

To curate the list, delete entries from `concepts`, or edit an entry's `title`
or `pages`. Compile reads only `kind`, `version`, `source_id`,
`source_version_id`, and each concept's `title` and `pages`. It recomputes
`action` when compiling. A list that repeats a concept, has an empty or
non-positive page list, or is not a concept list fails with exit 5
(`validation_failed`). A file that cannot be read or isn't JSON fails with
exit 2 (`invalid_input`).

## Bulk compile

`kc compile --concepts-file FILE` and `kc compile --all-from SOURCE_ID` each
exclude `--concept`, `--source`, and `--regenerate`.

- The list must have been made from the source's **latest version**. If it
  wasn't, compile fails with exit 3 (`stale_concept_list`) before any model
  call. Run `kc concepts` again.
- Every concept's compile is **pinned to that version**
  (`CompileOptions::source_version_id`). The version check and the page
  selection run in one read transaction, so a concept's page numbers are
  never applied to another version's pages. Suppose a revision is imported
  during the batch, either between two concepts or while the model is writing
  one. Then that concept fails, no proposal is created from the new version,
  and the remaining concepts are `not_attempted`. The command exits 3 with
  code `stale_concept_list` and names both versions. Proposals made before the
  change stay pending and cite only the old version. Discovery is pinned the
  same way: if the source changes before it finishes, it fails with
  `stale_concept_list` instead of reporting a mixed result.
- `--all-from` compiles nothing unless every discovery window succeeded, so a
  partial list never silently drops concepts.
- Each concept is compiled on its own by the ordinary compiler, restricted to
  its listed pages (`CompileOptions::page_numbers`). Every eligible listed page
  is sent, even without a lexical title match, because discovery found the
  concept there. A concept never receives the whole notebook.
- A concept with an open proposal is `already_open` and isn't recompiled. That
  makes an interrupted run safe to repeat, and it never supersedes work you are
  reviewing.
- One concept's failure does not stop the others. After two model failures in a
  row (usually Ollama not running), the remaining concepts are `not_attempted`.
- A concept that already has an article becomes an additive update proposal.
  If it adds nothing you want, reject it in review.

Progress goes to stderr. JSON `result` has `source_id`, `source_version_id`,
`discovery` (the concept list for `--all-from`, otherwise null), and `concepts`.
Each concept entry has `title`, `outcome` (`proposed`, `already_open`, `failed`,
or `not_attempted`), `proposal_id`, `operation`, `selected_page_count`, and
`error` (`code` and `message`, or null). If the source changed, `ok` is false
with code `stale_concept_list`. If any other concept failed or was not
attempted, `ok` is false with code `batch_incomplete`, and the exit code is the
highest per-concept code (4 for `not_attempted`). Proposals that succeeded stay
pending.

## Batch review and approval

`kc proposal preview --all-pending [--review-file PATH]` is read-only. In one
read transaction it builds each pending proposal's ordinary preview, the same
rendering, diff, and token as `proposal preview`.

- Valid previews form the **batch**, ordered by proposal ID.
- Invalid previews are `excluded`, each with its first issue. This covers
  validation failures, an untracked file at the destination, and stale bases.
  Fix them, or reject them, individually.
- The **batch token** is the SHA-256 of the canonical JSON
  `{"items":[{"preview_sha256":…,"proposal_id":…},…],"kind":"kc-batch-approval-v1"}`,
  with items in proposal ID order. Adding, removing, or changing any proposal
  changes it.

Human output prints one line per proposal (ID, create or update, destination,
and added and removed line counts) and each diff. With `--review-file`, every
diff goes to one new Markdown file instead, plus the exact Markdown of updated
articles and the approve command. An existing file is never replaced. JSON
`result` has `batch_sha256` (null when nothing can be approved), `proposals`
and `excluded` (each item shaped like a single preview), and `review_file`.

`kc proposal approve --all-pending --preview BATCH_SHA256` runs in one SQLite
write transaction. It rebuilds the batch and compares tokens.

- If any proposal was added, rejected, or changed since you previewed, or if
  the token is missing, it fails with exit 5 (`validation_failed`) and
  approves nothing.
- If nothing can be approved, it fails with exit 3.
- Otherwise every proposal in the batch is approved, each recording **its own**
  preview token, exactly as `kc proposal approve ID --preview TOKEN` would.
  Either all of them are approved or none are.

JSON `result` has `proposal_ids` and `status: "approved"`.

A batch never gives `--allow-overwrite-user-file` consent. Collisions stay
excluded and need the single-proposal commands. `kc proposal revoke` and
`kc proposal reject` still work on each proposal of an approved batch.

## Batch apply: `kc apply --all-approved`

This applies every approved proposal in proposal ID order, each through the
ordinary `kc apply`. Each article rebuilds and checks its approved token,
writes a durable journal, backs up, replaces the file atomically, and publishes
its database state, as described in [apply recovery](APPLY_RECOVERY.md).

**A batch is not one transaction across files.** If an apply fails, for example
because a file appeared at a destination after approval, the batch stops: that
proposal is `failed`, and later ones are `not_attempted` and stay approved.
Articles applied before it stay applied. If the process is killed, the
interrupted article is recovered by the existing journal protocol the next time
the project opens. Fix the problem and run the command again to continue.

A proposal approved individually with `--allow-overwrite-user-file` is
`skipped`. Apply it with `kc apply ID --allow-overwrite-user-file`.

JSON `result.proposals` lists `proposal_id`, `outcome` (`applied`, `failed`,
`skipped`, or `not_attempted`), `apply_run_id`, `vault_path`, and `error`. A
failure sets `ok` false with code `batch_incomplete` and the failed apply's
exit code.

## Limits

- Discovery quality depends on the model. On real notes, `gemma3:12b` listed
  sensible concepts, but also very broad ones ("Event") and narrow ones
  ("Committee"). Curating the list is expected.
- There is no semantic merging of synonyms beyond the model reusing a known
  title.
- Links between articles (`related_concepts`, see
  [concept identity](CONCEPT_IDENTITY.md#links-between-articles)) come only
  from each approved proposal. Applying one article in a batch never changes
  another article's preview or invalidates its approval. Compile offers the
  model the titles of pending and approved create proposals as well as applied
  articles. Because of that, concepts compiled in one batch can link to each
  other before any of them is applied.

## Possible later work

None of these is needed for the guarantees above. They would make bulk work
smoother:

- **Cross-file batch apply.** A failed batch can leave some articles applied
  and others still approved. A batch journal could make the whole batch apply
  or roll back as one unit. Today, rerunning `apply --all-approved` after
  fixing the problem continues the batch.
- **Skip updates that add nothing.** `compile --all-from` proposes an update
  for every concept that already has an article. It could skip a concept when
  every discovered page is already cited by its article, or offer a
  `--new-only` mode.
- **Synonym merging.** Discovery merges titles only by identity, or when the
  model reuses a known title. It could suggest probable synonyms, such as
  "Bayes' Law" and "Bayes' Theorem", for the user to confirm. It would never
  merge them automatically.
- **Discovery quality.** The real run listed some concepts that were too broad
  ("Event") or too narrow ("Committee"). Prompt tuning, a minimum-evidence
  rule, or ranking by page coverage could reduce how much curation the list
  needs.
- **Rendering of generated articles.** This is outside bulk concepts but shows
  in every batch: Markdown is over-escaped, stray evidence markers such as
  `\[4\]` remain, and related concepts are empty. These are STATUS items P0 2
  and 3.
- **Live check of the review file.** The review file now shows the complete
  article text only for updates, because a new article's diff already holds it.
  That change came after the real-model run, so it has only been checked by
  the automated tests.

## Verification

`tests/integration/bulk_concepts_tests.cpp` and
`tests/unit/concept_discovery_tests.cpp` (tag `[bulk]`) cover:

- strict reply parsing, identity merging, windows, the list format, and
  batch tokens;
- unreviewed pages being withheld from the model;
- known-title prompts, update and already-open actions, and audit rows;
- failed and invalid windows;
- page-restricted evidence and safe reruns;
- stale source versions, including a revision imported between two batch
  items, during generation, and during discovery;
- giving up after model failures;
- stale and changed batch tokens approving nothing;
- collisions being excluded;
- batch apply stopping and resuming.

`tests/cli/bulk_concepts_smoke.py`, registered with CTest as
`kc_cli_bulk_concepts`, runs the whole workflow through the real CLI against a
loopback fake model.

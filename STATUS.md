# Knowledge Compiler: status and what's left

Tested December 21, 2026 at revision `5f6db50` on an Apple M5 Pro with 48 GB
of RAM, macOS 27.2.1, Apple Clang 21.0.0 (`clang-2100.4.1.1`), Ollama 0.33.2,
and `gemma3:12b`. Each test, build, and model run ran on its own, as
`AGENTS.md` requires. This report replaces the earlier report from the same
day. The October report (`finish.md`) and the summer planning files are in
Git history.

## Bottom line

**You can now use it on your own notes.** The three blockers from the
previous report are fixed and were verified with the real model:

- **Article updates work.** Compiling an existing concept again with new
  sources produced an `update_article` proposal. It kept all 6 earlier claims,
  added textbook pages 62 and 63, backed up the previous file, and applied
  cleanly.
- **Handwritten notes are safe by default once flagged.**
  `kc import --handwritten` sent all 58 text pages of the Goodnotes export
  through Apple Vision OCR and held them for review, with no extra flags.
  Batch export and submit corrected two pages in one step, and submitting
  again changed nothing.
- **You can find your way back into a project.** `kc status` lists every
  source ID, its page counts, and the next command to run. `kc doctor` checks
  the config, database, Poppler, OCR, handwriting OCR, Ollama with the
  configured model, and pending recovery.

The biggest cost in this test was **review effort**: 56 of the 58 handwritten
pages still needed correcting, and Vision's text has many errors. Model
suggestions now reduce this to checking pages (see item 1). Generated articles also need polishing: leaked `[4]` markers,
heavy escaping, and empty sections.

## What I tested

| Check | Result |
| --- | --- |
| Review of the three fixes (`9fa14ef`, `cc17d07`, uncommitted status and doctor work) | Sound. I found and fixed one bug: `kc doctor` hints named `providers.*.default_provider`, but the `kc.json` key is `providers.*.default`. |
| Fresh `dev` configure, build, and test | **186/186 passed**, 0 warnings |
| Fresh `sanitized` (ASan and UBSan) build and test | **186/186 passed**, 0 warnings, no sanitizer reports |
| Formula benchmark unit tests | 15/15 passed (`out/formula-benchmark-clean/venv`) |
| `kc doctor` outside a project | Exit 2. Config check failed with a clear fix, and the tool checks still ran. |
| `kc init`, then `kc doctor` | Exit 0. All 9 checks passed, and schema 10 is current. |
| `import --handwritten` on the Goodnotes PDF; plain import of the textbook and a Markdown note | Passed. `--handwritten` on a `.md` file is refused with exit 2. |
| `kc status` before and after extraction | Listed all 3 IDs, page counts, and next steps |
| Extract the Goodnotes PDF (handwritten) | 16 s. 58 pages pending review, 1 failed (the blank cover). Exit 4. |
| Extract the textbook | 15 s. 59 ready, 5 pending review |
| `--export-dir` then `--submit-dir` with corrected pages 14 and 16 | 59 pages exported. 2 corrected, 57 left pending. A second submit reported 2 already reviewed and changed nothing. |
| Compile "Conditional Probability" (create, from the Goodnotes PDF) | Passed in 52 s. Approved and applied. |
| Compile it again from the textbook (**update**) | **Passed in 53 s.** `update_article` against the same article ID, with 6 claims retained. Approved, applied, and backed up. |
| `kc search` | Found the updated article |

The benchmark wasn't rerun. `--handwritten` sends pages to the existing Apple
Vision provider with unchanged settings, so the recorded Vision result still
applies: 2/35 exact matches and a 77.52% token edit rate. Rerun it before
changing any OCR engine or setting.

## What needs to be done, in priority order

### P0: biggest effect on using it with your notes

**1. Cut the review effort for handwriting. Done after this report's test
run.** `kc review extraction SRC_ID --suggest-dir DIR` writes a local vision
model's transcription beside each exported draft, and
`--submit-dir DIR --accept-suggestions 14,16` accepts the pages you checked.
Nothing is accepted automatically.

- **Benchmark:** 24/35 exact and a 7.77% token edit rate, against 2/35 and
  77.52% for Vision alone.
- **Real run:** all 59 exported Goodnotes pages in 26 minutes with
  `qwen3.8:27b`, no failures.
- **What remains:** you still have to compare each page with its image. The
  model sometimes corrects what you wrote. On page 30 it changed
  `p_X(2) = 1/2` to `1/4`, and on page 16 `P(A_1|A_2)` to `P(A_2|A_1)`.

**2. Treat a blank page as blank, not failed.** The Goodnotes cover makes
every extraction exit **4**, and `kc status` then shows "last extraction
failed" for the whole source, even though nothing went wrong. The page also
can't be accepted. Add a `blank` status, or allow accepting it as empty, and
leave blank pages out of the failure exit code.

**3. Stop evidence markers leaking into articles.** This is confirmed again
in the update run: the prose contains `\[4\]`, which is the model echoing
excerpt numbers. Strip them, or reject them in validation and prompt against
them.

**4. Make `kc` runnable as `kc`.** Every command the tool prints (`Approve
exact preview: kc ...` and the `next:` hints) starts with a bare `kc`, which
isn't on your PATH. Copying and pasting one fails with "command not found".
Add an install step such as `cmake --install` or a symlink into
`~/.local/bin`. This requires fixing migration discovery first:
`migration_directory()` still resolves from `argv[0]`, then falls back to the
source tree.

### P1: article quality and CLI polish

5. **Too much escaping.** `P\(A\|B\) \= 25\/204` renders correctly in reading
   view but is unreadable in the editor. Escape only characters that would
   start Markdown syntax in that position.
6. **Model formatting shows up literally.** `*k*` and `<sup>k</sup>` come out
   as plain text. Allow a safe subset, ideally including inline LaTeX
   `$...$`, or prompt the model to avoid formatting.
7. **Empty `## Related concepts` heading.** Hide it when the list is empty, or
   suggest existing articles as candidates.
8. **Misleading `no_evidence` message.** With `--source` given and the pages
   unreviewed, it still says "pass --source". Report how many matching pages
   are waiting for review instead.
9. **`kc --help` and `kc --version` exit with code 2.** They should exit 0.
10. **Suggest `--handwritten` automatically.** A Goodnotes PDF imported
    without the flag is still trusted as text. Warn at import when the PDF
    producer names a handwriting app, such as "iOS ... Quartz PDFContext".
11. **Stale `next:` hint.** `kc status` keeps suggesting `--export-dir DIR`
    while an export folder with unsubmitted edits already exists. Exporting
    into it is refused, which is correct, but the hint should point to
    `--submit-dir`.

### P2: before sharing it with other people

12. Each article copies the full source PDF into `vault/_sources/` under an ID
    name (22 MB for the Goodnotes file). Use readable names and document the
    disk use.
13. Search snippets include YAML frontmatter and escape characters. Index the
    body text only.
14. Add CI, a license, and a packaged release. The repository has none of
    these.
15. Add a vault integrity check and a search reindex command for articles
    edited or moved in Obsidian.
16. Add timeouts for Poppler and OCR child processes.
17. Refresh `docs/DEVELOPMENT_BASELINE.md`. It records the October compiler,
    and the build passes on the current one.

## How to use it today

```sh
export VCPKG_ROOT="$HOME/.local/share/knowledge-compiler/vcpkg"   # add to ~/.zshrc
cmake --preset dev && cmake --build --preset dev
KC="$PWD/build/dev/apps/kc/kc"   # printed hints say "kc"; substitute $KC

mkdir ~/kc-notes && cd ~/kc-notes && $KC init --vault vault
$KC doctor                                   # all checks should say ok
$KC import --handwritten "My Notes.pdf"      # typed PDFs/.md/.txt: no flag
$KC status                                   # source IDs and next steps
$KC extract SRC_ID                           # exit 4 can just be a blank page
$KC review extraction SRC_ID --export-dir my-notes-review
$KC review extraction SRC_ID --suggest-dir my-notes-review   # about 27 s a page
# compare page-NNNN.suggested.txt with page-NNNN.png and accept the ones that match;
# otherwise edit page-NNNN.txt (repeat as often as you like):
$KC review extraction SRC_ID --submit-dir my-notes-review --accept-suggestions 14,16
$KC compile --concept "Topic" --source SRC_ID
$KC proposal show PRP_ID                     # then the approve command it prints
$KC apply PRP_ID
```

Point Obsidian at `~/kc-notes/vault`. Compiling the same concept again with
new sources adds to its article. Typed Markdown and `.txt` notes need no
review and give the best results today.

## Housekeeping

- **The repository is still public and still contains both PDFs.**
  `ProbabilityGoodnotes.pdf` (your notes) and `introToProbability.pdf` (a
  purchased Kobo ebook) are tracked at `github.com/dmace27/wiki`. The new
  `.gitignore` and pre-commit guard only stop *new* PDFs. Run
  `git rm --cached` on both, and either rewrite history or make the
  repository private. The two newest local commits are not pushed.
- `build/` holds 2.5 GB of stale task builds. Only `dev`, `sanitized`, and
  `release` are needed.
- `out/` holds 3.1 GB of pilot and benchmark artifacts. Keep
  `out/formula-benchmark-clean/venv` for the benchmark.
- The empty `tmp/` directory at the repository root can be deleted.
- The November reports `docs/PROBABILITY_WORKFLOW_ERROR_REPORT.md` and
  `docs/TASK_3_VERIFICATION.md` are kept as evidence for the OCR decisions.

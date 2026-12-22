# Knowledge Compiler: status and what's left

Tested December 21, 2026 at revision `0473d85` on an Apple M5 Pro with 48 GB
of RAM, macOS 27.2.1, Apple Clang 21.0.0 (`clang-2100.4.1.1`), Ollama 0.33.2,
`gemma3:12b` for compiling, and `qwen3.8:27b` for page suggestions. Each test,
build, and model run ran on its own, as `AGENTS.md` requires. This report
replaces the earlier ones from the same day. Older reports are in Git history.

## Bottom line

**The full workflow works on your own notes, and handwriting review is now
mostly checking pages.** Since the last report, `--suggest-dir` and
`--accept-suggestions` were added (`0473d85`). Pages the model transcribed
went straight into a cited article.

What's left falls into three groups:

1. **Privacy.** Your notes PDF and a purchased ebook are out of the branch
   history, but GitHub still has to clear its cached copies.
2. **Trust in suggestions.** The model still changes what you wrote.
   `review.html` now highlights changed numbers, but not changed words or
   letters.
3. **Article output.** Nearly every punctuation mark is escaped. (`[1]`-style
   markers were on almost every sentence; item 4 fixed that.)

## What I tested

| Check | Result |
| --- | --- |
| `dev` build and test | **191/191 passed**, 0 warnings |
| `sanitized` (ASan and UBSan) build and test | **191/191 passed**, 0 warnings, no sanitizer reports |
| `kc init` and `kc doctor` in a fresh project | All 9 checks passed. Doctor checks `gemma3:12b` but not the suggestion model. |
| `import --handwritten` on a 4-page excerpt of the Goodnotes PDF (blank cover plus 3 note pages) | Passed |
| `kc extract` | 3 pages pending review, the blank cover failed, exit 4 (unchanged) |
| `--export-dir`, then `--suggest-dir` | 4 suggestions in **90 s**, including model load. That's about 22 s a page. |
| Spot-check of a suggestion against its page image | **Wrong.** You wrote `p_X(2) = P(X=2) = 1/2`; the suggestion says `1/4`. This is the same "fix" the previous report found. |
| Suggestion for the blank cover | `[illegible]`. Accepting it would store that as reviewed text for page 1. |
| `--submit-dir --accept-suggestions 2,3` | 2 accepted, 2 left pending, exit 0 |
| `kc status` afterwards | Still suggests `--export-dir`, though the folder has pages left to submit |
| `kc compile` from the two accepted pages | Passed in 39 s. The proposal is accurate to the notes, but has 16 `[N]` markers and escaped commas, periods, and apostrophes. |
| `kc --help`, `kc --version` | Both still exit 2 |

The formula benchmark wasn't rerun. No OCR or recognition code changed after
`0473d85`, and that commit records its own run: 24/35 exact and a 7.77% token
edit rate. Approve and apply weren't rerun either. They haven't changed since
the previous report, where both passed.

## What needs to be done, in priority order

### P0: do these first

**1. Have GitHub clear its cached copies of your PDFs.** The notes PDF (also
committed once under a misspelled name) and the ebook were removed from every
commit on `main` on December 21, 2026, and `main` was force-pushed. Both files
stay on disk, and `.gitignore` and the pre-commit guard keep them from being
added again. Nothing in the build, tests, or benchmark uses them.

What's left:

- ask GitHub Support to remove the cached commits, because GitHub still serves
  the old ones to anyone who has their IDs;
- delete or re-clone any other clone, and never merge or push the old history;
- treat both files as already copied: GitHub counted clones from 17 different
  sources in the two weeks before the cleanup.

**2. Make suggestion errors visible. Done after this report's test run.**
`--suggest-dir` now writes `review.html`, which shows each page image beside
its suggestion and highlights lines whose digits or comparison signs the Vision
draft lacks. Run it again on an existing folder to get the file without using
the model. On the 58 unreviewed pages of the Goodnotes export it highlights 249 of
1,118 lines (22%), including the four errors confirmed against page images: `1/2` changed to
`1/4` (page 30), `P(A_1|A_2)` swapped (page 16), and a wrong total and extra
factors (page 12). `dev` and `sanitized` each pass 196/196. The formula
benchmark wasn't rerun, because the prompt and recognition didn't change.

Still open: changed words and letters, a wrong `1`, and missing lines are not
highlighted. Prompt work, scored on the formula benchmark, could reduce the
errors themselves; keep page 30 as a regression case.

**3. Handle blank pages. Done after this report's test run.** Pages now have a
`blank` status. When OCR finds no text and the image shows only a background,
extraction exits 0 and the page needs no review. The Goodnotes cover turned out
to be a repeating dot pattern, not an empty page, so "background" means one
color or a pattern that repeats exactly across the page. A page with any other
mark still fails. On the full PDF the cover is `blank`, the other 58 pages are
pending review, and none failed.

Blank pages are not sent to the model, and a suggestion that is only
`[illegible]` can't be accepted. `dev` and `sanitized` each pass 203/203. The
formula benchmark wasn't rerun, because recognition didn't change.

Run `kc init` once in each existing project to add the status. A cover that
already failed keeps that status until `kc extract --force`, which also resets
reviewed pages, so leave it as is in a project you have already reviewed.

**4. Strip `[N]` evidence markers from articles. Done after this report's test
run.** `kc compile` now removes a marker such as `[1]` or `[1, 2]` before the
proposal is stored, if the same block cites those IDs. The footnotes still
carry the sources. Replaying a recorded `gemma3:12b` reply took it from 16
markers to 0 and changed nothing else. Telling the model not to write them made
no difference (still 16 in one run), so the prompt is unchanged. `dev` passes
204/204, and so did `sanitized` before that prompt text was taken out. The
formula benchmark wasn't rerun, because recognition didn't change.

Brackets that could be math or part of the sentence are kept, such as `a[1]`,
`uniform on [1, 2]`, and `as shown in [1]`, so an odd marker can still get
through. Proposals and articles made earlier keep their markers. Compile them
again with `--regenerate`; a normal update keeps the old text and may add a
second, clean copy of the same claim.

**5. Make `kc` runnable as `kc`.** This hasn't changed. Every hint the tool
prints starts with a bare `kc`, which isn't on your PATH. Add an install step
such as `cmake --install` or a symlink into `~/.local/bin`. First,
`migration_directory()` has to stop resolving from `argv[0]`.

### P1: article quality and CLI polish

6. **Too much escaping.** It now covers every `,` `.` `;` `'` `(` `)` `=` and
   `/`, for example `Mathematically\, ... P\(A\|B\) \= ...`. Escape only
   characters that would start Markdown syntax at that position.
7. **Math as LaTeX.** Accepted suggestions contain LaTeX between `$` signs, but
   articles write `P(A|B) = P(A ∩ B) / P(B)` as escaped plain text. Allow
   inline `$...$` in article text, which Obsidian renders. This also fixes the
   literal `*k*` and `<sup>` from the previous report.
8. **Configure the suggestion model and check it in `kc doctor`.**
   `qwen3.8:27b` is hard-coded (`page_transcription.hpp:16`), and only
   `--suggest-model` overrides it. Add `providers.llm.ollama.vision_model`, or
   a similar key, to `kc.json`, and have doctor check that the model is
   installed. It's a 17 GB model.
9. **Stale `next:` hint.** `kc status` still suggests `--export-dir DIR` while
   an export folder has pages left to submit. It should point to
   `--suggest-dir` or `--submit-dir`.
10. **Misleading `no_evidence` message.** With `--source` given, it still says
    "pass --source" when the real problem is pages waiting for review.
11. **`kc --help` and `kc --version` exit 2.** They should exit 0.
12. **Suggest `--handwritten` automatically** when the PDF producer names a
    handwriting app, such as Goodnotes' "iOS ... Quartz PDFContext".
13. **Empty `## Related concepts` heading.** It had content this time, but
    nothing stops it from being empty. Hide it when it's empty.

### P2: before sharing it with other people

14. Each article copies the full source PDF into `vault/_sources/` under an ID
    name (22 MB for the Goodnotes file). Use readable names and document the
    disk use.
15. Search snippets include YAML frontmatter and escape characters. Index the
    body text only.
16. Add CI, a license, and a packaged release.
17. Add a vault integrity check and a search reindex command for articles
    edited or moved in Obsidian.
18. Add timeouts for Poppler and OCR child processes.
19. Refresh `docs/DEVELOPMENT_BASELINE.md` to match the current compiler.

## How to use it today

```sh
export VCPKG_ROOT="$HOME/.local/share/knowledge-compiler/vcpkg"   # add to ~/.zshrc
cmake --preset dev && cmake --build --preset dev
KC="$PWD/build/dev/apps/kc/kc"   # printed hints say "kc"; substitute $KC

mkdir ~/kc-notes && cd ~/kc-notes && $KC init --vault vault
$KC doctor                                   # all checks should say ok
ollama pull qwen3.8:27b                      # suggestion model; doctor doesn't check it
$KC import --handwritten "My Notes.pdf"      # typed PDFs/.md/.txt: no flag
$KC extract SRC_ID                           # exit 4: some pages have marks but no text
$KC review extraction SRC_ID --export-dir my-notes-review
$KC review extraction SRC_ID --suggest-dir my-notes-review   # about 22-27 s a page
# Open my-notes-review/review.html. Check highlighted lines first, then the rest.
# Edit page-NNNN.txt for pages whose suggestion is wrong.
$KC review extraction SRC_ID --submit-dir my-notes-review --accept-suggestions 2,3
$KC compile --concept "Topic" --source SRC_ID
$KC proposal show PRP_ID                     # then the approve command it prints
$KC apply PRP_ID
```

Point Obsidian at `~/kc-notes/vault`. Compiling the same concept again with
new sources adds to its article.

## Housekeeping

- Clearing GitHub's cached copies of the two PDFs is item 1 above.
- `build/` is down to 821 MB, and `tmp/` is gone.
- `out/` still holds 3.1 GB of pilot and benchmark artifacts. Keep
  `out/formula-benchmark-clean/venv` for the benchmark.
- The November reports `docs/PROBABILITY_WORKFLOW_ERROR_REPORT.md` and
  `docs/TASK_3_VERIFICATION.md` are kept as evidence for the OCR decisions.

# Knowledge Compiler status

## December 26, 2026 · Mac app

The native app covers import, page review, concept discovery, article approval,
and vault publication. See [the Mac verification notes](apps/mac/NEXT.md) for
the review fixes, limitations, and remaining manual checks.

After the independent Opus review, the integrated development suite passed
296 tests. A subsequent single-version repair test passed all 84 assertions
for missing, edited and unreadable files. Swift Testing reported 122 tests
across 19 suites with the packaged engine. The optional speed suite was off.
The real-model workflow ran separately and passed in 81.6 seconds. The final
app bundle passed strict signature verification. See [the review follow-up](apps/mac/NEXT.md#opus-review-and-follow-up)
for the ten findings and fixes.

### Measurements before the Opus review

The release engine and worker processed an invented two-page PDF in 83.4 seconds
through the Swift workflow test. Reading and transcription took 60.5 seconds,
concept discovery 4.8 seconds, and writing 17.3 seconds. The local models were
`qwen3.8:27b` and `gemma3:12b`. The test published a cited Conditional Probability
article, read it back, checked history and search, and found no vault issues.

With the 121 MB PDF from the original review, the release service loaded nine
proposals in 0.52 seconds and added one in 1.90 seconds. This run used a simulated
40-page extraction and model responses with real file verification and vault
writes. The original proposals were unavailable, so the two runs differ in
citation content. The measured times exclude extraction and generation.

Verification ran one job at a time. The development suite passed 291 tests
before the final batch-review change. Its 27 affected tests passed afterwards.
The complete sanitizer suite passed 292 tests. Swift Testing reported 115
tests with optional suites gated by environment variables. The real-model
workflow and both packaged-engine tests passed separately, including reopening
the published article and its history.

After a 60-page large-demo tour, the release app used 138 MB and averaged
0.3% CPU over ten idle seconds. The demo uses 1275 × 1650 images. The earlier
300 dpi stress run used different images.

## Historical CLI report from December 21

The following describes the older CLI baseline. Its priorities and references
to the previous interface predate the native Mac app.

Tested December 21, 2026 at revision `e1ae4cb` on an Apple M5 Pro with 48 GB
of RAM, macOS 27.2.1, Apple Clang 21.0.0 (`clang-2100.4.1.1`), Ollama 0.33.2,
`gemma3:12b` for compiling, and `qwen3.8:27b` for page suggestions. Each test,
build, and model run ran on its own, as `AGENTS.md` requires. This report
replaces the earlier ones from the same day. Older reports are in Git history.

### December 21 findings

**Everything works from start to finish, and the four P0 problems from the
last report are fixed.** I checked them with a real run:

- **Blank pages.** The Goodnotes cover is now `blank`, extraction exits 0, and
  the cover is never sent to the model.
- **Suggestion errors.** `review.html` highlighted the line where the model
  turned your `1/2` into `1/4`.
- **Evidence markers.** The new article has no `[N]` markers. The previous run
  had 16.
- **The PDFs.** Both are gone from every commit on GitHub.

Three things now stand between this project and a tool you can use every day:

1. **Making one article takes too much manual work.** You name each concept
   yourself and run three commands for it, one with a 64-character token.
2. **Articles don't link to each other.** Without links, an Obsidian vault is a
   folder of separate pages, not a knowledge base.
3. **Articles are hard to read as Markdown.** Nearly every punctuation mark is
   escaped, and the math is plain text, not LaTeX.

## What I tested

| Check | Result |
| --- | --- |
| Fresh `dev` configure, build, and test | **204/204 passed**, 0 warnings |
| Fresh `sanitized` (ASan and UBSan) configure, build, and test | **204/204 passed**, 0 warnings, no sanitizer reports |
| Upgrading last session's schema-10 project | `kc doctor` flagged it and named the fix. `kc init` applied migration 011. The old failed cover stays failed, as documented. |
| Fresh project, `import --handwritten` on a 4-page Goodnotes excerpt (cover plus 3 note pages) | Passed |
| `kc extract` | **Exit 0.** 1 blank page and 3 pending review, with 0 failed (it exited 4 before). |
| `--export-dir` | Exported 3 pages. The cover was skipped. |
| `--suggest-dir` | 3 suggestions in 82 s, including model load. It wrote `review.html` and flagged 5, 2, and 5 lines. |
| Known error on page 4 (`1/2` written, `1/4` suggested) | **Highlighted** as line 24 |
| `--accept-suggestions 1` (the blank page) | Refused with exit 2 |
| `--accept-suggestions 2,3` | 2 accepted |
| `kc status` afterwards | Correct counts, but still suggests `--export-dir` |
| Compile, show, approve, and apply "Conditional Probability" | All passed. Compile took 39 s. |
| Resulting article | **0 `[N]` markers** (16 before), and accurate to the notes. Every `,` `.` `;` `'` `(` `)` `=` `/` is still escaped. `related_concepts` was empty, so there are **no links**. |
| `kc search "prosecutor fallacy"` | Found it. The snippet shows the escape characters. |
| `kc --help`, `kc --version` | Both still exit 2 |

The formula benchmark wasn't rerun. Recognition and the prompt haven't changed
since `0473d85`, which recorded 24/35 exact and a 7.77% token edit rate.

## What needs to be done, in priority order

### P0: needed before it's pleasant to use

**1. Make `kc` runnable as `kc`.** This is unchanged from the last two
reports. Every hint the tool prints starts with a bare `kc`, which isn't on
your PATH, so copying one fails. The approve command includes a 64-character
preview token, so typing it by hand isn't realistic. Add an install step, such
as `cmake --install` into `~/.local` or a symlink in `~/.local/bin`. First,
`migration_directory()` has to stop resolving from `argv[0]`.

**2. Make readable Markdown.** Escape only characters that would start Markdown
syntax at that position. Today a sentence reads
`Mathematically\, ... P\(A\|B\) \= P\(A ∩ B\) \/ P\(B\)\,`. The same fix cleans
search snippets. Then allow inline `$...$` math. Your accepted pages already
contain LaTeX, and Obsidian renders it. Today the article turns it into plain
text, so `\frac{25}{204}` becomes `25/204`.

**3. Link articles to each other.** The renderer already writes
`[[Title]]` links for `related_concepts`, but the model left that list empty,
even though the article has a "Related Concepts" section about Bayes' Law.
There are two ways to fix this:

- give the model the titles of existing articles and ask it to pick related
  ones;
- after rendering, link any existing article title that appears in the text.

**4. Compile more than one concept at a time.** Today you must know every
concept name in your notes and, for each one, run compile, show, approve, and
apply. Bulk concept discovery is listed as deferred in
`docs/ARCHITECTURE.md`. For a 59-page notebook it decides whether this is a
tool or a chore. A first version could look like this:

- `kc concepts SRC_ID` asks the model for the concepts each source covers;
- `kc compile --all-from SRC_ID` creates one pending proposal per concept;
- `kc proposal approve --all-pending` approves proposals after you've reviewed
  them, for example in one combined preview.

Keep the approval step, but make it one step, not one step per article.

### P1: polish

5. **Configure the suggestion model and check it in `kc doctor`.**
   `qwen3.8:27b` (17 GB) is hard-coded in `page_transcription.hpp:16`. Add a
   `kc.json` key for it, and have doctor check that it's installed.
6. **Stale `next:` hint.** After export, suggest, and submit, `kc status`
   still says `--export-dir DIR`. It should say `--suggest-dir`,
   `--submit-dir`, or `compile`, depending on the folder's state.
7. **`kc --help` and `kc --version` exit 2.** They should exit 0.
8. **Misleading `no_evidence` message.** With `--source` given, it says "pass
   --source" when the real problem is pages waiting for review.
9. **Suggest `--handwritten` automatically** when the PDF producer names a
   handwriting app, such as Goodnotes' "iOS ... Quartz PDFContext".
10. **Suggestion checking misses words.** `review.html` highlights changed
    digits and comparison signs, but not swapped letters such as `P(A_1|A_2)`
    and `P(A_2|A_1)`, or missing lines. Comparing variable names and
    subscripts with the Vision draft would catch the swap that is already
    known.
11. **A failed cover in an older project** stays failed until
    `kc extract --force`, which also discards reviews. A command to recheck
    just the failed pages would avoid that.

### P2: before sharing it with other people

12. Each article copies the full source PDF into `vault/_sources/` under an ID
    name (22 MB for the full Goodnotes file). Use readable names and document
    the disk use.
13. Add CI, a license, and a packaged release, such as a Homebrew formula.
    None exist yet.
14. Add a vault integrity check and a search reindex command for articles
    edited or moved in Obsidian.
15. Add timeouts for Poppler and OCR child processes.
16. Refresh `docs/DEVELOPMENT_BASELINE.md` to match the current compiler.
17. Write a short "first project" guide. The README and `docs/` describe the
    design well, but there's no single page that walks a new user from
    install to a first article.

## How to use it today

```sh
export VCPKG_ROOT="$HOME/.local/share/knowledge-compiler/vcpkg"   # add to ~/.zshrc
cmake --preset release && cmake --build --preset release
cmake --install build/release --prefix "$HOME/.local"   # puts kc in ~/.local/bin
export PATH="$HOME/.local/bin:$PATH"                     # add to ~/.zshrc too

mkdir ~/kc-notes && cd ~/kc-notes && kc init --vault vault
kc doctor                                    # all checks should say ok
ollama pull qwen3.8:27b                      # suggestion model; doctor doesn't check it
kc import --handwritten "My Notes.pdf"       # typed PDFs/.md/.txt: no flag
kc extract SRC_ID                            # blank pages are skipped automatically
kc review extraction SRC_ID --export-dir my-notes-review
kc review extraction SRC_ID --suggest-dir my-notes-review    # about 22-27 s a page
# Open my-notes-review/review.html. Check highlighted lines first, then the rest.
# Edit page-NNNN.txt for pages whose suggestion is wrong.
kc review extraction SRC_ID --submit-dir my-notes-review --accept-suggestions 2,3
kc compile --concept "Topic" --source SRC_ID
kc proposal show PRP_ID                      # prints the approve command; copy it as is
kc apply PRP_ID
```

Point Obsidian at `~/kc-notes/vault`. Compiling the same concept again with
new sources adds to its article. Run `kc init` once in any project made before
migration 011.

## Housekeeping

- **PDF history.** GitHub's `main` no longer contains the two PDFs. The
  remaining steps are from the last report:
  - ask GitHub Support to clear its cached old commits;
  - re-clone any other copies;
  - assume the files were already copied.

  Local refs under `refs/t3/` (T3 Code checkpoints) still point at old commits
  with the PDFs. They're local only, so never push with `--all` or `--mirror`.
- The remote branch `feat/blank-pages` points at the same commit as `main` and
  can be deleted.
- `out/` holds 3.1 GB of pilot and benchmark artifacts. Keep
  `out/formula-benchmark-clean/venv` for the benchmark.
- The November reports `docs/PROBABILITY_WORKFLOW_ERROR_REPORT.md` and
  `docs/TASK_3_VERIFICATION.md` are kept as evidence for the OCR decisions.

## Plain summary: what stands between now and finished

The hard part is done. The tool reads your notes, including handwriting, and
lets you check every page. It writes articles that cite the exact page they
came from, and it never changes your vault without your approval. All the
tests pass. I ran the whole process on real pages of your notes, and it
worked.

What's left is making it pleasant to use instead of merely correct. There are
four pieces of work.

First, it needs to install like a normal program, so that typing `kc` works
and you can copy the commands it prints.

Second, the articles need to read well. Right now they are full of
backslashes, and the math is plain text instead of real formulas.

Third, the articles need to link to each other, because those links are the
whole point of using Obsidian.

Fourth, you need a way to turn a whole notebook into articles in one pass.
Today you name each topic yourself and approve each article one by one.

After those four, it would be a tool you could use every week on your own
notes. To be truly polished and ready for other people, it also needs smaller
fixes to messages and hints, an installer, automatic testing on GitHub, a
license, and a short getting-started guide.

Handwritten notes will always take some of your time. The model's
transcriptions are good, but it sometimes quietly fixes your math into
something you didn't write. The highlighting catches changed numbers, but you
still have to read each page against its image. That's a limit of the model,
not a missing feature. Typed notes skip that step entirely.

# Knowledge Compiler: status and what's left

Tested December 21, 2026 at revision `4b8a4f7` on an Apple M5 Pro with 48 GB
of RAM, macOS 27.2.1, Apple Clang 21.0.0 (`clang-2100.4.1.1`), Ollama 0.33.2,
and `gemma3:12b`. This report replaces `finish.md`, `PLANNING.md`, `MVP.md`,
and `docs/MVP_IMPLEMENTATION_PLAN.md`, which have been removed. Those files
remain in Git history.

## Bottom line

The core pipeline works. Import, extract, review, compile, approve, apply, and
search all ran end to end on real notes with the real local model. The
deterministic suites passed in both the development and sanitizer builds.

Three things blocked day-to-day use on your notes. All three were fixed
after this report was first written:

1. **Fixed: updating an article that already exists.** Every update compile
   used to fail because Gemma omits `article_id`.
2. **Fixed: Goodnotes handwriting cost too much manual work.**
   `kc import --handwritten` turns on Apple Vision OCR and review for every
   page, and pages can be corrected in one batch. The OCR text itself still
   has as many errors as before.
3. **Fixed: the CLI gave you no way back into a project.** `kc status` now
   lists every source with its ID and page review counts, and `kc doctor`
   checks the tools and model the pipeline needs.

Also, before you push again: **this GitHub repository is public and contains
`ProbabilityGoodnotes.pdf` (your personal notes) and `introToProbability.pdf`
(a purchased Kobo ebook).** See [Housekeeping](#housekeeping).

## What I tested

| Check | Result |
| --- | --- |
| Fresh `dev` configure, build, and test | Passed **171/171**. The build had 0 warnings. |
| Fresh `sanitized` build and test (ASan and UBSan) | Passed **171/171**. |
| Formula benchmark unit tests (`docs/benchmarks`) | Passed 15/15 with `out/formula-benchmark-clean/venv`. System Python errors on 3 tests because Pillow isn't installed. |
| `kc init` in a new scratch project | Passed. Applied 9 migrations. |
| Import Goodnotes export (59 pages) and textbook PDF (64 pages) | Passed |
| Extract textbook | 15 s. 59 pages were native and 5 were sent to OCR. |
| Extract Goodnotes with defaults (Tesseract) | 11 s. **58 pages were marked `native` and became eligible for compile without review.** Page 14 read `P(A/B) F P(B) A)`. |
| Extract Goodnotes with `apple-vision --force --ocr-all --require-review` | 15 s. All 58 pages were held for review. The text was readable but still had many errors, such as "belifa baed on enidere". |
| Compile before review | Correctly returned `no_evidence` without calling the model. The message is misleading. |
| Correct pages 14 and 16, then compile "Conditional Probability" | Passed in 47 s. Every claim was grounded in your page text, and the arithmetic was correct. |
| `proposal show`, `approve`, `apply`, `search` | Passed. The article and its source PDF were written to the vault, and search found it. |
| Automatic selection on the textbook ("Birthday Problem") | Passed in 40 s. Selected 7 pages. |
| Typed Markdown note ("Cellular Respiration") | Passed in 21 s. |
| **Additive update** of the applied article (`compile` again on the same concept) | **Failed both times** with `required property 'article_id' not found`. |

The sanitizer build ran in the background while the two extractions and the
"Conditional Probability" compile ran, so those three timings may be
inflated. The Birthday Problem, Cellular Respiration, and update timings were
measured with nothing else running. Rerun one at a time for clean numbers, as
`AGENTS.md` now requires.

## What needs to be done, in priority order

### P0: needed before you use it on your own notes

**1. Fix article updates. Done.** `ModelRunner` now sets the requested
`article_id` on update responses before parsing them, replacing whatever the
model returned. A mismatched `operation`, `title`, or `slug` is still rejected
because it can mean the model wrote about another concept. Regression tests
cover a missing, wrong, and malformed ID, and a create followed by an update
passed with `gemma3:12b`.

**2. Make handwriting safe to import. Done.** `kc import --handwritten FILE`
makes extraction use Apple Vision on every page and hold each for review. You
still have to pass the flag: a Goodnotes PDF imported without it is trusted as
text. A possible follow-up is to suggest the flag when the PDF producer field
names a handwriting exporter, such as Goodnotes' "iOS Quartz PDFContext".

**3. Make the review queue workable for 58 pages. Done for batches.**
`kc review extraction SOURCE_ID --export-dir DIR` writes every pending page,
and `--submit-dir DIR` submits the ones you edited. On the 59-page Goodnotes
export, a debug build submitted 3 edited pages in 3 s and accepted the other 55
in 36 s. `--accept-unchanged` accepts drafts as they are, but nothing yet
records them as "accepted with errors". An LLM cleanup pass that suggests
corrections is also still open.

UniMERNet reached 9/35 exact formulas in the benchmark, but it isn't
connected to extraction yet. Formulas remain the weakest area, at 77.5% token
edit rate for Vision.

**4. Add `kc status` and a source list. Done.** `kc status` lists each source
and ID with ready, pending-review, and failed counts for the current pages of
its latest version, plus open proposals, articles, pending recovery, and the
next command to run. It is read-only and does not run recovery.

### P1: quality problems found in generated articles

**5. Evidence ID markers leak into the prose.** Two of the three proposals
contain `[1]`, `[2, 7]`, and similar markers, which are the model echoing
excerpt numbers. They end up in the vault as `\[1\]`. Strip them, or reject
them in validation and tell the model not to write them.

**6. Over-escaped Markdown makes the files hard to read in Obsidian.** Every
`,`, `.`, `(` and `)` is backslash-escaped, for example
`P\(A\|B\) \= 25\/204`. Reading view renders this correctly, but the source
and editing views are noisy. Limit escaping to characters that actually
trigger Markdown syntax in that position.

**7. Model formatting shows up as literal text.** Gemma wrote `*k*` and
`<sup>k</sup>` in the Birthday Problem proposal, and the writer escapes them.
Either allow a small safe subset, such as italics and inline LaTeX `$...$`,
which would also help formulas, or prompt the model to avoid formatting.

**8. Related concepts come back empty,** leaving an empty
`## Related concepts` heading. Hide the heading when the list is empty, or
offer links to existing articles as candidates.

**9. The `no_evidence` message is misleading.** When `--source` was given but
the pages are unreviewed, the error still says "pass --source". Report the
actual reason, for example: "N matching pages are awaiting review; run kc
review extraction ...".

**10. A blank page is reported as an OCR failure.** Goodnotes page 1 is a
decorative cover, and it shows as `failed` on every extraction. It also can't
be accepted (`invalid_state`). Add a "blank" status, or allow "accept as
empty".

### P2: polish and releasing it to other people

11. `kc --help` and `kc --version` exit with code **2**. They should exit 0.
    The parser catch path calls `app.exit()` and then returns 2.
12. Fix the install blocker: `migration_directory()` in `apps/kc/main.cpp`
    still resolves migrations from `argv[0]`, then falls back to the source
    tree. An installed `kc` run through `PATH` on another machine can't find
    its migrations.
13. **Done:** `kc doctor` checks the config, paths, SQLite integrity and
    schema version, Poppler, the OCR and handwriting engines, the Ollama
    model, and pending recovery, with a fix for each problem.
14. Each article copies the whole source PDF into `vault/_sources/` under a
    cryptic ID name, which is 22 MB for the Goodnotes file. Consider readable
    names, and document the disk use.
15. Search snippets include YAML frontmatter and escape characters. Index only
    the body text.
16. Add CI, a license, and a packaged release. The repository has none of
    these.
17. Add a vault integrity check and a search reindex command for articles you
    edit or move in Obsidian.
18. Add timeouts for Poppler and OCR child processes.

## How to use it today with your notes (workarounds)

```sh
export VCPKG_ROOT="$HOME/.local/share/knowledge-compiler/vcpkg"   # add to ~/.zshrc
cmake --preset dev && cmake --build --preset dev
KC="$PWD/build/dev/apps/kc/kc"

mkdir ~/kc-notes && cd ~/kc-notes && $KC init --vault vault

$KC doctor                      # confirm Poppler, OCR, and Ollama are ready
$KC import --handwritten "My Notes.pdf"
$KC status                      # lists source IDs and the next step for each
$KC extract SRC_ID      # exits 4 if a page, such as a blank cover, has no text
$KC review extraction SRC_ID --export-dir my-notes-review
# fix each page-NNNN.txt beside its image; submit as often as you like
$KC review extraction SRC_ID --submit-dir my-notes-review
$KC compile --concept "Topic" --source SRC_ID
$KC proposal show PRP_ID        # then the approve command it prints
$KC apply PRP_ID
```

Point Obsidian at `~/kc-notes/vault`. Typed Markdown and `.txt` notes need no
review and work best right now. Compiling the same concept again proposes an
update to its existing article.

## Housekeeping

- **The repository is public** (`github.com/dmace27/wiki`). It contains your
  Goodnotes export and a commercial ebook. Remove them from the repository,
  add `*.pdf` (except the benchmark fixture) to `.gitignore`, and consider
  rewriting history or making the repository private. Deleting them only in a
  new commit leaves them in history.
- `build/` contains 2.5 GB of stale task builds (`task2a`, `task3-sanitized`,
  `verify`, and others). Only `dev`, `sanitized`, and `release` are needed.
- `out/` holds 3.1 GB of earlier pilot and benchmark artifacts. Keep
  `out/formula-benchmark-clean/venv` if you'll rerun the benchmark.
- The empty `tmp/` directory at the repository root can be deleted.
- `docs/DEVELOPMENT_BASELINE.md` lists the October compiler (`clang-2100.1.1.101`).
  The build still works on the newer compiler, so the document needs a
  refresh but nothing is broken.
- The November reports `docs/PROBABILITY_WORKFLOW_ERROR_REPORT.md` and
  `docs/TASK_3_VERIFICATION.md` were kept. They are recent, and other
  documents link to them as evidence for OCR decisions.

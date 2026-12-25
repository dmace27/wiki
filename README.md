# Knowledge Compiler

Knowledge Compiler turns PDFs, scans, and Markdown learning notes from any
subject into a personal, source-grounded Obsidian knowledge base. The MVP uses
one trustworthy, repeatable loop to compile any requested concept into a cited,
reviewable article.

**New here?** [Your first project](docs/FIRST_PROJECT.md) takes you from
install to a first article in Obsidian. The rest of this README explains each
step in depth.

## The Mac app

A native app covers everyday use: drop in notes, check handwritten pages beside
their text, choose concepts, read each new article, and add it to your vault.
It shares projects with `kc`, so you can use either one at any time.

```bash
apps/mac/build.sh --install    # builds it, then copies it to ~/Applications
```

This needs the setup under [Foundation build](#foundation-build) (the vcpkg
checkout and build tools), but not Xcode: the Command Line Tools are enough.
Run it again after pulling changes. The build is signed for this Mac only.

| Key | Action |
| --- | --- |
| Command-O | Add notes |
| Command-K | Search articles |
| Command-Return | Confirm a page, or add the open article |

The app does no work while it waits: no timers, no animation, no GPU. Reading,
transcribing, and writing run in a separate low-priority helper, one job at a
time, and the local models are unloaded when the work is done.
[DESIGN.md](apps/mac/DESIGN.md) has the design rules and
[ENGINE.md](apps/mac/ENGINE.md) the contract between the app and the C++ code.

## Foundation build

The project uses C++23, CMake, Ninja, and vcpkg manifest mode. The supported
development target for this baseline is **macOS on Apple Silicon** with the
`arm64-osx` triplet. Other platforms still need their own clean verification
before being advertised as supported.

| Tool | Requirement | Verified version |
| --- | --- | --- |
| Compiler / standard library | Apple Clang 21 with matching Xcode Command Line Tools; C++23 | Apple Clang 21.0.0 (`clang-2100.4.1.1`) on macOS 27.2.1 |
| CMake | 3.25 or newer (preset schema 6 and `--fresh`) | 4.4.0 |
| Ninja | 1.11 or newer | 1.13.2 |
| Git | 2.x; required by vcpkg versioned manifests | See the [baseline verification](docs/DEVELOPMENT_BASELINE.md) |
| vcpkg checkout | Exact commit below, matching `vcpkg.json` | Tool release 2026-04-08 |

Install the Command Line Tools with `xcode-select --install` if needed. Install
CMake, Ninja, and Git, for example with `brew install cmake ninja git`, and
confirm `clang++ --version`, `cmake --version`, `ninja --version`, and
`git --version` before configuring. PDF/OCR programs and Ollama are not needed
to build or run the deterministic tests.

From the repository root, create a dedicated **persistent** vcpkg checkout.
The Git checkout pins both port definitions and bootstrap tool metadata; the
manifest's `builtin-baseline` pins dependency versions. Keep both pins together
when deliberately upgrading dependencies. Use a full clone, not a shallow
clone, so vcpkg can read the versioned port history.

```bash
export VCPKG_ROOT="$HOME/.local/share/knowledge-compiler/vcpkg"
mkdir -p "$(dirname "$VCPKG_ROOT")"
git clone https://github.com/microsoft/vcpkg.git "$VCPKG_ROOT"
git -C "$VCPKG_ROOT" checkout --detach d015e31e90838a4c9dfa3eed45979bc70d9357fc
"$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics
```

For an existing dedicated checkout, skip `git clone`, fetch its history with
`git -C "$VCPKG_ROOT" fetch origin`, then repeat checkout and bootstrap. Export
`VCPKG_ROOT` in every new shell, or save that export in your shell configuration.
Do not put this checkout under `/tmp` or inside `build/`.

The first configure downloads and compiles the manifest dependencies and needs
internet access. The presets install them into `$VCPKG_ROOT/installed-kc`,
shared across the three configurations and retained when build directories are
recreated. Downloads and dependency build trees also stay under `VCPKG_ROOT`.
No global `vcpkg integrate install`, existing CMake cache, or manually supplied
`CMAKE_PREFIX_PATH` is required. To reproduce the source-only dependency check,
set `export VCPKG_BINARY_SOURCES=clear` before the first configure; normal
development may use vcpkg's default binary cache.

Configure from fresh state, build, and run the development tests:

```bash
cmake --fresh --preset dev
cmake --build --preset dev --parallel 4
ctest --preset dev
```

For warnings-as-errors with AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
cmake --fresh --preset sanitized
cmake --build --preset sanitized --parallel 4
ctest --preset sanitized
```

Build the optimized executable separately:

```bash
cmake --fresh --preset release
cmake --build --preset release --parallel 4
```

### Install `kc`

The tool prints follow-up commands, such as `next:` hints and the exact
`kc proposal approve ... --preview TOKEN` line, that start with a bare `kc`.
Install it once so you can copy them as printed. The supported install puts
the binary in `~/.local/bin` and its database migrations in
`~/.local/share/kc/migrations`:

```bash
cmake --fresh --preset release
cmake --build --preset release --parallel 4
cmake --install build/release --prefix "$HOME/.local"
export PATH="$HOME/.local/bin:$PATH"   # add to ~/.zshrc if it isn't there yet
kc --version
```

An installed `kc` finds its migrations relative to its own binary
(`<prefix>/bin/kc` → `<prefix>/share/kc/migrations`), even when it runs through
PATH or a symlink, so it doesn't need this checkout. Any `--prefix` works.
Rerun the three build and install commands after pulling changes, then run
`kc init` in existing projects to apply new migrations. To uninstall, remove
the files listed in `build/release/install_manifest.txt`.

While developing, you can instead link the dev build, which then uses this
checkout's `migrations/` directory and picks up every rebuild:

```bash
mkdir -p ~/.local/bin && ln -sf "$PWD/build/dev/apps/kc/kc" ~/.local/bin/kc
```

`release` intentionally disables test targets; test results come from `dev` and
`sanitized`. All presets select the native triplet (`arm64-osx` on the supported
host); an explicit triplet override requires a fresh configuration and matching
compiler architecture. `--fresh` discards old CMake cache/toolchain paths while
retaining installed dependencies. For a completely empty application build
tree, rename the corresponding `build/dev`, `build/sanitized`, or
`build/release` directory first. Never copy another developer's build cache.

If configuration refers to `/scripts/buildsystems/vcpkg.cmake`, `VCPKG_ROOT`
was not exported. If it refers to an old `/tmp` path, export the persistent root
and run the `--fresh` configure command again. Use the same compiler and SDK for
all three presets; after changing them, reconfigure each preset so vcpkg can
rebuild dependencies for the new compiler ABI.

ICU is **not** part of this baseline: SQLite enables FTS5 and default JSON1,
without its optional `unicode` feature. The pinned SQLite port otherwise makes
an unnecessary optional ICU lookup for static libraries; the project disables
that lookup. Concept identity uses the manifest's utf8proc dependency for
NFC normalization and full case folding, independently of SQLite's `NOCASE`.
Curl must come from the manifest's CMake config package, rather than the macOS
system SDK. CMake 3.29+ uses linker-aware archive deduplication (CMP0156), with
first-occurrence ordering on 3.31+ (CMP0179). CMake 3.25–3.28 can still emit
Apple linker warnings about repeated static libraries; those repetitions are
dependency ordering, not duplicate object definitions. Prefer the verified
CMake version for a warning-free build.

See [the dated clean-build evidence](docs/DEVELOPMENT_BASELINE.md) for dependency
versions, test results, and the release smoke check. [CI and releases](docs/RELEASING.md)
describes the GitHub Actions workflow.

### Keep personal files out of Git

Enable the commit guard once per clone:

```bash
git config core.hooksPath .githooks
```

Put notes, ebooks, and exports in `private/`, which Git ignores, or outside
this repository. A project can live there too: run
`kc --project private/notes init`. Markdown and text files are protected only
in `private/` or inside a kc project, because elsewhere they look like
ordinary documentation.

`.gitignore` also covers PDF, EPUB, and Goodnotes files, imported sources, and
exported page drafts anywhere in the repository. The [pre-commit hook](.githooks/pre-commit)
blocks these files even when they are force-added or already tracked, and
blocks everything inside a nested kc project, whatever its vault is called. To
publish a document on purpose, add a `!/path/to/file` exception to `.gitignore`.

### Use a project

Initialize a project without starting Ollama or Tesseract:

```bash
kc --project /path/to/project init --vault vault
```

The command creates `kc.json`, project-local storage directories, and applies
all pending SQLite migrations transactionally.

Import Markdown, text, or PDF sources from the project directory (or pass
`--project` explicitly):

```bash
kc import "./Probability Notes Week 8.pdf"
```

Each normal import creates a **new logical source**, even for the same filename
or identical bytes. SHA-256 deduplication reuses immutable project-local bytes
without merging source identities. Keep the returned source ID to explicitly
revise that document:

```bash
kc import --source src_01J... "./Updated Notes.pdf"
```

Explicit revisions preserve the source's display name and kind. Repeating its
current bytes is idempotent; changed bytes create a new latest version. Returning
to historical bytes also creates a new latest version and preserves all old
citations. Multi-file imports continue after individual failures and report
all successes and errors, returning a nonzero exit code if any file fails.
For existing projects, run `kc init` once to apply migration 003 before importing
with this version. See [source identity rules](docs/SOURCE_IDENTITY.md) for
renames, shared storage, batch JSON, and migration details.

Extract the latest immutable version using the source ID returned by import:

```bash
kc extract src_01J...
```

Markdown and TXT sources produce one native logical page. PDF extraction uses
the local `pdftoppm` and `pdftotext` programs, retains a PNG for every page, and
uses the configured local OCR provider when native text is unusable. Tesseract
is the default. On macOS 13 or later, select `apple-vision` in
`providers.ocr.default` to try on-device handwriting OCR. Use `--ocr-page N`
for selected handwritten pages with unreliable embedded text, or `--ocr-all`
for a whole PDF. Use `--force` to run extraction again on an existing source;
it also resets reviewed pages. To recheck only failed pages, such as a cover
that failed before blank pages had their own status, use `--retry-failed`.
`kc import` warns when a PDF looks like it came from a handwriting app such as
Goodnotes and suggests `--handwritten`; it never changes the setting itself.
See the [extraction guide](libs/extraction/README.md).

Review extraction evidence before compilation. The terminal surface keeps the
rendered image path, extracted text, and extraction status together. Correct a
page inline or from a UTF-8 file; either form records a new text hash and marks
the page `reviewed`:

```bash
kc review extraction src_01J...
kc review extraction src_01J... --page 3 \
  --text-file corrected-page.txt
```

For handwritten PDFs, mark the source at import and correct pages in a batch:

```bash
kc import --handwritten "./My Notes.pdf"
kc extract src_01J...
kc review extraction src_01J... --export-dir ./out/my-notes-review
# Optional: write page-NNNN.suggested.txt files with a local vision model, and
# review.html to check them beside the page images.
kc review extraction src_01J... --suggest-dir ./out/my-notes-review
# Edit each page-NNNN.txt beside its page-NNNN.png, or accept checked suggestions.
kc review extraction src_01J... --submit-dir ./out/my-notes-review \
  --accept-suggestions 14,16
```

This uses Apple Vision (macOS 13 or later) on every page, whatever `kc.json`
selects. See [batch correction](docs/REVIEW_EXPERIENCE.md#correct-many-pages-in-a-batch).

To correct an OCR draft against its page, export the draft to a new file, edit
it beside the opened image, and preview the diff before submitting. The export
prints the preview and submit commands with the draft's text hash, so the
submission is refused if extraction replaced the draft in the meantime. See
[the correction loop](docs/REVIEW_EXPERIENCE.md#correct-an-ocr-draft-against-its-page).

Use `--page N --open-image` to launch the verified page image beside terminal
text, or `--page N --accept` to mark inspected OCR text reviewed without copying
it. Corrections to cited pages create new current identities while retaining
old text, images, and citations, even after rejection. `--force` follows the
same provenance-preserving revision policy. See [review workflow](docs/REVIEW_EXPERIENCE.md).

The local model layer uses the Ollama settings in `kc.json` to request a
schema-constrained proposal for the selected concept. It validates the exact
resolved canonical display title, its new or stored slug, and all returned citations
against supplied page text and records a redacted `model_runs` audit entry.
Compile relevant extracted pages into a pending proposal with:

```bash
kc compile --concept "Markov Chains"
```

Add one or more `--source src_01J...` options to restrict the evidence set.
Compilation deterministically matches the requested title and its meaningful
terms across source names and page text. If a concept is only implicit, passing
one or more `--source src_01J...` options treats those sources as curated
evidence when no lexical match exists. The compiler stores normalized citations
transactionally and never writes vault files. Invalid model output remains only
a redacted failed model run and cannot become a pending proposal.

Configuration, extracted pages, citations, and proposals share
[strict JSON contracts](docs/JSON_CONTRACTS.md). Integer fields reject decimal
and exponent notation, booleans, strings, negatives, and out-of-range values
before conversion. Every proposed section must contain meaningful cited prose;
repeated section keys remain supported for multiple examples.

Case/Unicode/whitespace variants update the same concept while preserving its
display title, slug, and filename. Slug collisions and nonportable titles fail
before model generation. See [concept identity rules](docs/CONCEPT_IDENTITY.md)
for Windows device names, Unicode behavior, legacy projects, and language limits.

Updates are additive by default: a compilation using only semester B sources
retains semester A's approved explanations, examples, relationships, and exact
historical citations. Duplicate visible claims merge citation support. Use
`compile --concept TITLE --source SOURCE_ID --regenerate` to explicitly propose
replacement; `proposal show` lists removed and added claims before approval.
Updates capture the applied article revision and managed bytes. Managed edits
or another apply invalidate the proposal; compile and review again. Keep manual
notes outside the markers. See [accumulated knowledge and legacy recovery](docs/ACCUMULATED_KNOWLEDGE.md).

To turn a whole reviewed source into articles, let the model list its concepts,
curate the list, and review the proposals together. You still approve once,
deliberately, and each article is still applied atomically:

```bash
./build/dev/apps/kc/kc concepts src_01J... --out concepts.json
./build/dev/apps/kc/kc compile --concepts-file concepts.json   # or: compile --all-from src_01J...
./build/dev/apps/kc/kc proposal preview --all-pending --review-file review.md
./build/dev/apps/kc/kc proposal approve --all-pending --preview BATCH_SHA256
./build/dev/apps/kc/kc apply --all-approved
```

See [bulk concepts](docs/BULK_CONCEPTS.md) for the merge rules, the list
format, and what happens if an apply fails partway.

Approve a reviewed proposal, then apply it as a separate operation:

```bash
kc proposal list --status pending
kc proposal show prp_01J...
kc proposal approve prp_01J... --preview PREVIEW_SHA256
kc apply prp_01J...
```

`proposal show` displays exact complete Markdown, a rendered diff, destination,
collisions/validation issues, and citation evidence. Its copyable approval
command binds the inspected preview token. `proposal preview` gives a focused
rendering/diff, including diagnostics for invalid stored state. Use `proposal
revoke` to return an unused approval to pending; `proposal reject` accepts pending
or unused approved work. These actions never edit articles. Any changes after
approval require a fresh preview/approval; unrelated user bytes remain intact.

Approval never changes the vault. Application verifies and copies every cited
immutable source, renders page-linked footnotes, writes the article through an
atomic temporary-file replacement, and updates audit/citation/search state only
after that replacement succeeds. Existing generated articles retain every byte
outside their `kc:managed` markers, and the complete previous file is backed up
under `.knowledge-compiler/backups/`.

New articles use quoted YAML strings, an actual empty alias list when needed,
and no inferred tags. Aliases become user-owned after creation; updates preserve
frontmatter and index the aliases actually stored there. Generated text renders
as readable literal text, escaping only characters that would start Markdown
syntax, and inline `$...$` math renders in Obsidian. The writer supplies
related links and source footnotes. See
[Markdown metadata and rendering](docs/MARKDOWN_METADATA.md) for supported text,
legacy metadata, and validation rules.

If a create proposal collides with an untracked `<Concept title>.md`, `kc apply`
refuses to overwrite it. After reviewing that exact collision, the explicit
`--allow-overwrite-user-file` flag permits replacement and still creates a
recovery backup.

Apply now journals and synchronizes backups, source copies, article replacement,
and database publication. Interrupted operations recover when opening the project;
conflicting external edits are preserved. Upgrade with `kc init` for migration 007.
Inspect or restore exact historical revisions with explicit review:

```bash
kc history
kc restore run_01J...
kc restore run_01J... --preview SHA256_FROM_INSPECTION
kc recover
```

See [durable apply and reviewed restoration](docs/APPLY_RECOVERY.md) for conflict
recovery, retained artifacts, durability guarantees, and legacy snapshot limits.

Search applied articles locally by title, alias, and readable article body:

```bash
kc search "markov chains"
kc --json search "transition probability" --limit 5
```

Results include the article title and project-relative vault path. Title and
alias matches rank ahead of body-only matches, and the query is treated as
literal keywords rather than raw SQLite FTS syntax.

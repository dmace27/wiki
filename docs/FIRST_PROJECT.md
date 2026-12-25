# Your first project

This guide takes you from a fresh clone to your first article in an Obsidian
vault. It covers the shortest path only. The [README](../README.md) and the
other [technical documents](README.md) explain each step in depth.

The guide assumes a Mac with Apple Silicon, the supported target. Typed notes
(Markdown, text, or PDFs with real text) go straight from import to compile.
Handwritten notes add a review step, where you check each page's text against
its image.

**Prefer an app to a terminal?** Do step 1 and set up vcpkg as in step 2, then
run `apps/mac/build.sh --install` and open Knowledge Compiler from
`~/Applications`. It asks where your notes should live and does steps 3 to 7
with buttons. The steps below use the command line.

## 1. Install the tools

```sh
xcode-select --install                    # Apple Clang and the macOS SDK
brew install cmake ninja git              # build tools
brew install poppler tesseract            # PDF rendering, text, and OCR
brew install ollama                       # or the app from ollama.com
ollama pull gemma3:12b                    # writes the articles
ollama pull qwen3.8:27b                   # only for handwritten notes
```

Ollama must be running (`ollama serve`, or the menu-bar app) whenever you
compile an article or ask for page suggestions. Everything runs on your Mac.
No note text leaves it.

## 2. Build `kc`

Set up the pinned vcpkg checkout once, as the
[README](../README.md#foundation-build) describes, then build:

```sh
export VCPKG_ROOT="$HOME/.local/share/knowledge-compiler/vcpkg"   # add to ~/.zshrc
cmake --preset release && cmake --build --preset release
cmake --install build/release --prefix "$HOME/.local"
export PATH="$HOME/.local/bin:$PATH"                              # add to ~/.zshrc
```

The first configure builds every dependency and takes a while. Later builds
are quick.

`kc --version` should now work in any new shell.

## 3. Create a project

A project holds your imported sources, its state database, and the vault that
Obsidian opens. Keep it outside the repository, or in its ignored `private/`
folder.

```sh
mkdir ~/kc-notes && cd ~/kc-notes
kc init --vault vault
kc doctor
```

Every `doctor` check should say `ok`. Each failed check names its fix, such as
a missing program or a model to pull.

## 4. Import and extract your notes

```sh
kc import "Week 3 Notes.pdf"             # typed PDF, .md, or .txt
kc import --handwritten "My Notes.pdf"   # handwritten PDF, such as a Goodnotes export
```

`import` prints a source ID like `src_01J...`. Use it in the next commands as
`SRC_ID`.

```sh
kc extract SRC_ID
```

Typed pages are ready right away, so skip to step 6. Handwritten pages are
recognized with Apple Vision and wait for your review. Blank pages, such as a
notebook cover, are detected and skipped.

## 5. Review handwritten pages

A model never sees a handwritten page until you have checked its text. Export
the pages, ask the local vision model for suggestions, and compare them with
the page images:

```sh
kc review extraction SRC_ID --export-dir my-notes-review
kc review extraction SRC_ID --suggest-dir my-notes-review   # about 25 s a page
```

Open `my-notes-review/review.html`. Each page shows its image beside the
model's suggested text. A highlighted line has a number or comparison sign that
the first recognition didn't read there. Check those first, then read the rest
of the page, because changed letters, symbols, and missing lines aren't
highlighted. The model sometimes quietly "fixes" math into something you
didn't write.

For each page:

- if the suggestion is right, note its page number;
- if it's wrong, edit that page's `page-NNNN.txt` and leave it out of the list.

Then submit. In this example, the suggestions for pages 2 and 3 were right:

```sh
kc review extraction SRC_ID --submit-dir my-notes-review --accept-suggestions 2,3
```

`kc status` shows how many pages still need review.

## 6. Compile an article

Name a concept your notes cover. `--source` limits the evidence to this
source:

```sh
kc compile --concept "Conditional Probability" --source SRC_ID
```

This creates a pending proposal and prints its ID, `prp_01J...`. Nothing is
written to the vault yet.

## 7. Review, approve, and apply

```sh
kc proposal show PRP_ID
```

`proposal show` prints the exact article, the citation behind each claim, and
an approve command that includes a preview token. Read the article. If it's
right, copy the approve command and run it:

```sh
kc proposal approve PRP_ID --preview PREVIEW_SHA256
kc apply PRP_ID
```

`apply` writes `vault/Conditional Probability.md`. Each claim has a footnote
that links to the page it came from.

## 8. Open it in Obsidian

Open `~/kc-notes/vault` as a vault in Obsidian. Search it from the terminal
with `kc search "conditional probability"`.

## What next

- **More notes on the same concept.** Import and review them, then compile
  the same concept again. The new material is added to the existing article.
  Text you write outside the `kc:managed` markers is never changed.
- **Undo.** `kc history` lists applied changes, and `kc restore RUN_ID`
  returns an article to an earlier revision after you review it.
- **Older projects.** After you update `kc`, run `kc init` in each existing
  project to apply new database migrations. `kc doctor` tells you when one is
  needed.

- **Many articles at once.** `kc concepts SRC_ID` lists what your notes cover,
  and [Bulk concepts](BULK_CONCEPTS.md) shows how to write and approve them
  together.

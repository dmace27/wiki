# Source copies and vault maintenance

This page covers how kc names the source copies that article footnotes link
to, how much disk they use, and the two commands that check and repair the
vault after you edit or move articles in Obsidian: `kc vault check` and
`kc vault reindex`.

## Source copy names

Every footnote links to a copy of its source inside the vault, so Obsidian can
open the cited PDF page without leaving the vault. The copies live in the
configured `vault.source_directory` (`_sources` by default). A copy is named
after the source and the first 12 hex digits of its SHA-256:

```text
vault/_sources/Lecture Notes (3f9a12bc0d4e).pdf
```

```markdown
[^pg_01J...]: [Lecture Notes.pdf, p. 3](_sources/Lecture%20Notes%20%283f9a12bc0d4e%29.pdf#page=3)
```

The name depends only on the source's display name (its file name at the
first import) and its exact bytes:

- **Stable.** Display names never change, and the bytes of a source version
  are immutable, so a copy's name never changes and footnote links keep
  working. PDF footnotes add `#page=N`.
- **Unique.** A new revision of a source has different bytes and gets a
  different hash, so it never overwrites the copy that older articles cite. If
  two different files ever produced the same name, kc would refuse the apply,
  because it checks the SHA-256 of an existing copy before using it.
- **Shared.** Every article and every page that cites the same bytes links to
  one copy. Importing the same bytes again also reuses it.
- **Safe.** Characters that break paths or Obsidian links
  (`/ \ : * ? " < > | # ^ [ ] %`), control characters, and runs of whitespace
  become single spaces. The name part is at most 80 bytes, never splits a
  UTF-8 character, and never starts with a dot, which would hide the file. An
  empty result becomes `source`. Link targets are percent-encoded as described
  in [Markdown metadata](MARKDOWN_METADATA.md#source-links-and-final-article-checks).

### Existing vaults

Before this change, copies were named `SRC_ID-VER_ID.pdf`. Existing vaults need
no migration and no command:

- When the legacy copy of a source version already exists, kc keeps linking to
  it. Updating an existing article therefore leaves its footnotes unchanged and
  does not add a second copy of a large PDF.
- Sources first cited after the upgrade get readable names.
- `kc restore` brings back the exact bytes of an old revision. If those bytes
  link to a copy, legacy or readable, that is no longer in the vault, restore
  copies it back from the retained source first.

There is no command that renames legacy copies, and you shouldn't rename them
by hand: the links are inside the managed section, which must stay as kc wrote
it. Legacy names keep working indefinitely.

## Disk use

A project keeps each imported file twice:

1. the retained, immutable original under `sources/` (outside the vault), which
   extraction and evidence checks read; and
2. one copy in the vault's source directory per distinct set of bytes that an
   applied article cites.

So a 22 MB handwritten-notes PDF costs about 44 MB in total, however many articles
cite it. Each new revision of a source that an article cites adds one more copy
in the vault. Rendered page images under `.knowledge-compiler/pages/` come on
top of this.

kc never deletes source copies, because restorable history may link to them.
`kc vault check` reports the number of copies, their total size, and which ones
no current article links to. You can delete an unlinked copy yourself if you
don't need to restore old revisions that cite it. If you later restore such a
revision, restore copies the file back.

## `kc vault check`

Read-only. It opens the state database (which, like every command, first
recovers interrupted applies), scans every Markdown file in the vault except
hidden folders such as `.obsidian` and `.trash` and the source directory, and
reports issues. Each issue has a `code`, a `severity`, the article it concerns,
a project-relative `path`, a `message`, and a `fix`.

| Code | Severity | Meaning |
| --- | --- | --- |
| `article_missing` | error | The recorded file is gone, and no single other file has its `article_id`. |
| `article_unsafe` | error | The recorded path is a symlink, not a regular file, or outside the vault. |
| `article_unreadable` | error | The file is not readable UTF-8. |
| `frontmatter_changed` | error | `kc_schema`, `article_id`, or `title` changed, or the YAML is invalid ([rules](MARKDOWN_METADATA.md#frontmatter-and-alias-ownership)). |
| `managed_markers_changed` | error | The two `kc:managed` marker comments are missing, repeated, or out of order. |
| `managed_section_changed` | error | Text between the markers differs from what kc last wrote, so kc refuses updates ([rules](ACCUMULATED_KNOWLEDGE.md)). |
| `source_copy_missing` | error | A footnote links to a source copy that is not in the vault. The fix names the retained file to copy back. |
| `source_copy_changed` | error | A linked source copy's bytes differ from the imported source, or it is a symlink. |
| `article_moved` | warning | The recorded file is gone, but exactly one other Markdown file has its `article_id`. Run `kc vault reindex`. |
| `article_duplicate` | warning | Another file has the same `article_id`, for example a copy made in Obsidian. kc only updates the recorded file. |
| `search_missing`, `search_stale` | warning | The search entry is missing, or differs from the entry reindex would write now: the tracked title, the frontmatter aliases, and the readable body of the current file. Run `kc vault reindex`. |
| `article_untracked` | info | A file has kc frontmatter for an article kc does not track. |

Notes you add outside the managed section are fine. They only make search
stale until you reindex.

The check exits 0 when there are no errors, even with warnings, and 5 when
there is at least one error. JSON output:

```json
{"ok": false, "command": "vault check",
 "result": {"articles_checked": 3, "errors": 1, "warnings": 1,
            "issues": [{"code": "managed_section_changed", "severity": "error",
                        "article_id": "art_...", "title": "Markov Chains",
                        "path": "vault/Markov Chains.md", "message": "...", "fix": "..."}],
            "source_copies": {"directory": "vault/_sources", "files": 2,
                              "bytes": 22817304, "unlinked": []}},
 "error": {"code": "checks_failed", "message": "1 vault error found"}}
```

## `kc vault reindex`

Rebuilds every article's search entry from its current file, in one SQLite
transaction: the title kc tracks, the aliases in the file's frontmatter, and the
file's readable body (`domain::searchable_text`: no frontmatter, ownership
markers, footnotes, link targets, or Markdown escapes). Apply, restore, and
reindex build the entry with the same code, so manual notes and alias edits
become searchable, frontmatter does not, and `kc vault check` reports the entry
as current right after a reindex.

If an article's recorded file is missing and exactly one Markdown file in the
vault has its `article_id`, reindex records that file as the article's new
path, after the same destination checks that apply uses (a `.md` file inside
the vault, outside the source directory, and not another article's path).
Later updates and restores write to the new path. An approval made before the
move no longer matches its preview, so approve again.

Reindex never writes Markdown or source files. An article it cannot read, or
whose compiler-owned frontmatter changed, keeps its previous search entry and
is listed under `skipped`, and the command exits 5 with code
`reindex_incomplete`. Otherwise it exits 0:

```json
{"ok": true, "command": "vault reindex",
 "result": {"reindexed": 3,
            "moved": [{"article_id": "art_...", "from": "vault/Markov Chains.md",
                       "to": "vault/Probability/Markov Chains.md"}],
            "skipped": []}}
```

kc writes source links relative to the vault root (`_sources/...`). Moving an
article into a subfolder keeps those links unchanged; whether a viewer resolves
them from a subfolder depends on its link settings.

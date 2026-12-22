# Concept identity and portable titles

Implemented October 12, 2026 for task 3 of the former release plan.

## Identity and display

A concept's identity key is its title with horizontal whitespace normalized,
Unicode NFC normalization, and full locale-independent Unicode case folding.
The pinned manifest dependency **utf8proc 2.11.3** supplies the Unicode rules;
SQLite `NOCASE` is not used to resolve concepts. Accents and punctuation remain
significant. For example:

| Requests | Identity |
| --- | --- |
| `Photosynthesis`, `photosynthesis`, ` PHOTOSYNTHESIS ` | One concept. |
| `Cellular  Respiration`, `Cellular<TAB>Respiration` | One concept. |
| `Café`, `CAFÉ`, `Cafe` plus U+0301 | One concept. |
| `Straße`, `STRASSE` | One concept (full case folding). |
| `Биология`, `БИОЛОГИЯ` | One concept. |
| `Résumé`, `Resume` | Distinct concepts. |
| `A-B`, `A B` | Distinct identities, but a slug collision (see below). |

New display titles use NFC and single ASCII spaces: leading/trailing Unicode
space separators are trimmed; internal runs of those separators and tabs are
collapsed. Line breaks, Unicode control/format characters, embedded NULs, and
malformed UTF-8 are rejected. Normalized titles must occupy 1–200 UTF-8 bytes.
Compatibility normalization, transliteration, locale-specific casing, aliases,
and semantic equivalence do not establish identity. In particular, full case
folding does not impose Turkish locale-specific rules.

An applied article retains its **article ID, exact stored display title, slug,
and recorded filename/path**. Compile resolves this identity before selecting
evidence or calling the model, supplies its exact title and slug in the prompt,
and requires the response to retain them. The application sets the article ID
on update responses itself, replacing any ID the model returns. A historical Unicode hash slug is
not regenerated during an update. Pending create proposals reuse the first
pending display spelling; a newer proposal supersedes only the same identity,
including approved-but-unused work. Other concepts remain pending.

Approval and apply check the same current identity. Case-only legacy update
payloads are read/rendered with the stored display title; their immutable JSON
history is preserved. Search returns that canonical title and recorded path.
Identity claims and destination ownership are checked again under the proposal
publication/apply write transaction, including changes made during generation.

## Slug and destination collisions

Slugs remain ASCII kebab-case. ASCII letters/numbers are retained, apostrophes
are omitted, other punctuation separates words, and `+`, `#`, `&`, `@` become
`plus`, `sharp`, `and`, `at`. Titles without ASCII letters/numbers after case
folding receive a stable FNV-1a `concept-<16 hex digits>` slug over the identity
key. A hash is a naming fallback, not a uniqueness guarantee.

**Collision policy: reject and ask for a more specific title.** There is no
implicit merge or automatic suffix. `A-B` and `A B` both produce `a-b`; once one
is applied or pending/approved, compiling the other fails with `invalid_concept`
and a diagnostic naming both concepts **before any model call or audit run**.
Choose a title such as `A B Theory`, or reject conflicting unused pending work
before compiling again. Rejected/superseded proposals do not reserve slugs.
The same checks guard apply if conflicting state appears after approval.

A destination already recorded for another article is also rejected before
compilation and at apply, even with `--allow-overwrite-user-file`. On
case-sensitive filesystems apply refuses a sibling filename that would alias
under Unicode/case rules on another platform. The overwrite flag applies only
to an untracked user file at the permitted destination.

## Portable filenames

New articles use `<normalized display title>.md`. The title validation runs at
compile time, in model/domain proposal validation, and before approval/apply.
These component rules are independent of the host operating system:

- Reject `/`, `\`, `<`, `>`, `:`, `"`, `|`, `?`, `*` and control/format characters.
- Reject titles ending in a dot after whitespace normalization, including `.`
  and `..`; trailing horizontal whitespace is normalized away for new titles.
- Reject Windows device names case-insensitively, even before an extension:
  `CON`, `PRN`, `AUX`, `NUL`, `COM1`–`COM9`, `LPT1`–`LPT9`, `CONIN$`, `CONOUT$`.
  Superscript digits ¹/²/³ are also reserved for COM/LPT; spaces before a device
  name's extension are conservatively rejected.
- Bound the UTF-8 title to 200 bytes, leaving room for `.md` and temporary-file
  suffixes within common 255-byte/UTF-16 component limits.

`C++`, `C#`, apostrophes, and non-Latin titles are supported. Article database
paths and CLI output use explicit UTF-8 conversions; native filesystem paths
use the platform encoding (UTF-16 on Windows). Temporary article paths preserve
the native filename rather than round-tripping through a local code page.
These are portable component rules; project-root length, configured directory
names, filesystem permissions, and OS support remain separate constraints.
The advertised/verified target remains macOS arm64. This task does not advertise
unverified Windows/Linux binaries or claim native testing on those systems.

## Retrieval language support

Automatic evidence selection NFC-normalizes and case-folds Unicode text,
retains letters/numbers/combining marks from all scripts, and compares title
phrases or all meaningful title terms at whitespace/punctuation boundaries.
Programming symbols use the same named words as before. The small ASCII `s`
heuristic and English function-word list are retained; there is no general
stemming, translation, dictionary segmentation, or semantic search.

French accents, Cyrillic capitalization, and standalone non-Latin title phrases
match. A title embedded in an unbroken Chinese/Japanese/Thai sentence may need
curation, as may inflected or implicitly described concepts. Use:

```bash
kc compile --concept "量子力学" --source SOURCE_ID
```

The existing `no_evidence` diagnostic explicitly suggests `--source`. Empty
normalized phrases never match empty/punctuation-only pages. Punctuation-only
or symbol-only titles can still be compiled from curated sources. Normalized
copies are used only for ranking; citation offsets retain the original UTF-8
page bytes.

Search checks the **exact identity key first in result ordering**, so case and
NFC variants (including `Straße`/`STRASSE`) find the canonical page even when
FTS5's token folding differs. This also supports exact punctuation-only concept
names. Free-text title/alias/body retrieval still uses literal AND terms and
SQLite `unicode61 remove_diacritics 2`; it may return accent-insensitive or
punctuation-separated matches for distinct concepts. Such retrieval matches
never merge identities or redirect updates. Invalid UTF-8 queries are rejected.

## Links between articles

Articles link to each other through the proposal's `related_concepts`. This
uses the identity rules above; it never merges or renames concepts.

**Known concepts.** `kc compile` sends the model the title and aliases of every
applied article and every pending or approved `create_article` proposal,
excluding the target. Including proposals lets concepts compiled one after
another link before any of them is applied. Concepts named in the selected
evidence come first, then the rest by title, up to 200 entries. The prompt asks
the model to choose related concepts from the evidence, to use exact known
titles, to give a reason, and to cite the excerpts that show the connection.

**Normalization.** After the proposal passes citation validation, and before
an update's approved content is merged in, the compiler:

1. replaces a related title that names a known concept with that concept's
   exact title. It checks the identity key, then aliases, then the
   punctuation-insensitive lexical form (`Bayes Rule` → `Bayes' Rule`). A name
   that two known concepts share is left unchanged, so it stays an
   unresolved link rather than a guess;
2. removes entries for the target concept itself;
3. merges entries for the same concept, combining citations and keeping the
   first nonempty reason; and
4. adds a known concept the model left out when one of the article's cited
   quotes names it by title, or by an alias that resolves to that concept
   alone under the order in step 1. An alias that two concepts share, or one
   equal to another concept's title, adds no link by itself; a quote that also
   names one of them by title links only that one. The new entry has an empty
   reason, and its citations are those quotes. An update does not add a
   concept that its approved article already relates to.

Every step copies citations that already passed validation, so no link is
uncited.

**Rendering.** Related concepts render as `- [[Title]] — reason [^page]`,
under the model's `related_concepts` section when it wrote one, or else under
a `## Related concepts` heading. With no related concepts there is no heading.
In generated paragraphs and bullets, the first mention of each related concept,
matched like the lexical form above, becomes `[[Title]]`, or
`[[Title|shown text]]` when the wording differs. The link is written inside
the readable Markdown rendering (see
[Markdown metadata](MARKDOWN_METADATA.md#generated-content-policy)), so text
around it keeps its usual escaping. A mention inside `$...$` math, a converted
`<sup>`/`<sub>` tag, or a URL-like word is never linked, a link never crosses
an emphasis marker, and a mention joined to a neighbour by a markup character
such as `_` or `#` stays plain; a later mention is linked instead. Longer
titles are matched first; headings, reasons, citations, and the article's own
title are never linked, and each concept is linked once per article. Links come only from the
approved proposal, so applying another article never changes this article's
preview or invalidates its approval token.

**Unresolved links.** A related concept with no article is kept as a link.
Obsidian shows it as unresolved, and it resolves when that concept is compiled,
because new articles are named `<title>.md`. Links into an existing article
are not added retroactively: the earlier article links back after its next
update, and Obsidian's backlinks pane shows the reverse link meanwhile.

**Moved and renamed files.** Links use the article's title, not its path, so
moving an article to another vault folder keeps them working. Run
[`kc vault reindex`](VAULT_MAINTENANCE.md) afterwards; it also makes aliases
edited in Obsidian available to later compiles. Do not rename an article's
file: new `[[Title]]` links would not find it, and Obsidian's automatic link
updates would edit other articles' managed sections, which
`kc vault check` reports as `managed_section_changed`.

## Concept discovery

`kc concepts` merges model-suggested titles with these same rules and nothing
else: case, whitespace, and NFC variants become one concept, while synonyms stay
distinct. Nonportable titles and distinct titles sharing a slug are listed as
skipped, never renamed. Each remaining title is then resolved exactly as
compile resolves it, so an applied article keeps its stored title and becomes
an update. See [bulk concepts](BULK_CONCEPTS.md).

## Existing projects

No schema migration is needed for the rejection policy. Existing schema-3
article/proposal rows are compared in C++ using the shared rules. The previous
SQLite constraints remain secondary safeguards; no IDs, paths, citations, or
approved article bytes are rewritten merely by opening a project.

If legacy data contains multiple articles equivalent under Unicode folding or
NFC, compile and exact search report an ambiguous identity and preserve both.
There is no automatic merge/deletion. Back up the project and curate those
records/pages before updating that concept; a general rename/merge repair CLI
is outside this task. Legacy unsafe filenames produce validation diagnostics
rather than creating another platform-dependent page. Unapplied legacy slugs
that differ from the new Unicode rules require recompilation; their old
proposal history remains available and the replacement uses the canonical slug.

## Verification

The deterministic regression suite covers create → review → approve → apply →
case/whitespace/Unicode update → search for biology, accented Latin, Cyrillic,
Chinese, and punctuation-only concepts; pending Unicode supersession;
applied/pending slug collisions without model calls; collisions introduced
during generation or after approval; tracked destination protection; canonical
rendering of legacy case-only updates; historical Unicode slugs/custom paths;
ambiguous old Unicode rows; portable filename rejection; strict invalid UTF-8
and NUL title handling; non-English lexical matches; and explicit CJK curation.

Tests reside in `tests/unit/concept_identity_tests.cpp`,
`tests/integration/compiler_tests.cpp`, and
`tests/integration/vault_writer_tests.cpp`. The CLI compile regression also
checks portable-title errors. Run:

```bash
cmake --build --preset dev --parallel 4
ctest --preset dev
cmake --build --preset sanitized --parallel 4
ctest --preset sanitized
cmake --build --preset release --parallel 4
```

Final measured results are recorded in task 3's completion entry in the former release plan (Git history).
Local configure/build/test logs are under ignored `.cache/task-3/`. All model
journeys use deterministic injected responses; no real-model quality or other
finish-plan task is implied by these identity tests.

The normalization APIs follow the
[utf8proc API reference](https://juliastrings.github.io/utf8proc/doc/utf8proc_8h.html).
The portable device-name/component rules follow
[Microsoft's filename rules](https://learn.microsoft.com/en-us/windows/win32/fileio/naming-a-file).

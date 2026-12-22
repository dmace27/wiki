# Data Contracts

## General conventions

- IDs are opaque ULIDs with a type prefix: `prj_`, `src_`, `ver_`, `pg_`, `art_`,
  `prp_`, and `run_`.
- Timestamps are UTC RFC 3339 strings.
- Content hashes use lowercase SHA-256 hex.
- Text is valid UTF-8 without embedded NULs. Source text and line endings are
  preserved; citation offsets count UTF-8 bytes.
- JSON uses `snake_case` keys and JSON Schema Draft 2020-12.
- A source version is immutable. Citations use `page_id`, which belongs to a
  specific immutable source version.

## Project configuration format

```json
{
  "schema_version": 1,
  "project_id": "prj_01J00000000000000000000000",
  "paths": {
    "sources": "sources",
    "vault": "vault",
    "state": ".knowledge-compiler/state.sqlite",
    "cache": ".knowledge-compiler"
  },
  "vault": {
    "source_directory": "_sources",
    "generated_section_id": "knowledge-compiler"
  },
  "providers": {
    "llm": {
      "default": "ollama",
      "ollama": {
        "base_url": "http://127.0.0.1:11434",
        "model": "gemma3:12b",
        "timeout_seconds": 300,
        "vision_model": "qwen3.8:27b"
      }
    },
    "ocr": {
      "default": "tesseract",
      "language": "eng"
    }
  }
}
```

`model` is the text model `kc compile` uses. `vision_model` is the vision
model that suggests page transcriptions (`kc review extraction --suggest-dir`).
It is optional: a `kc.json` written before the key existed keeps working and
uses `qwen3.8:27b`. `kc init` writes it in new projects. `kc doctor` checks
that both models are pulled.

`api_key_env` is not part of the current configuration schema. Unknown keys
are rejected; provider extensions require an explicit contract change.

## Extracted page schema

The authoritative schema is [extracted-page.schema.json](../schemas/extracted-page.schema.json).
See [Strict JSON contracts](JSON_CONTRACTS.md) for numeric bounds, exact IDs,
structural validation, and shared semantic checks.

Markdown and TXT sources create one logical page. Each PDF page creates exactly
one page record, even when text or OCR extraction fails.

The optional `extraction_method` records the original extraction as `native`,
`ocr`, or `unknown`. Review preserves that method when it accepts or edits
the text. The optional `require_review` records the explicit policy for
re-extraction of the same source version. A native page with this policy and
any page with `ocr_unreviewed` status must be reviewed before compilation.
A `failed` page may have text that extraction missed. A `blank` page has nothing
on it: it needs no review and is never used as evidence.

## Citation schema

The authoritative schema is [citation.schema.json](../schemas/citation.schema.json).
See [Strict JSON contracts](JSON_CONTRACTS.md) for numeric bounds, exact IDs,
structural validation, and shared semantic checks.

Validation requirements:

1. `page_id` must exist.
2. `0 <= start_char < end_char <= page.text.length`.
3. The whitespace-normalized page substring and `quote` must match.
4. Each generated block must contain at least one valid citation.

The application numbers excerpts from the selected pages for each request.
The model returns excerpt IDs in each block and related concept's citations
array. ModelRunner checks the IDs and expands them into exact quotes and
half-open byte ranges in the original UTF-8 page text. Malformed or unknown
IDs fail validation before a proposal can enter review.

Models also tend to repeat those IDs in prose, as in `greater than zero [1].`
ModelRunner removes such a marker from block text and relationship reasons when
the block's own citations contain every ID in it, so the footnotes keep the
provenance. Brackets that may be content stay: indices (`a[1]`), and anything
after an operator or an introducing word (`x = [1]`, `uniform on [1, 2]`).

## Article proposal schema

The compiler stores the expanded proposal. The generated content is limited
to the supported article operations and fields.

The authoritative schema is [article-proposal.schema.json](../schemas/article-proposal.schema.json).
See [Strict JSON contracts](JSON_CONTRACTS.md) for numeric bounds, exact IDs,
structural validation, and shared semantic checks.

## Markdown format

The compiler owns only the content between `kc:managed` markers. The writer
builds source footnotes itself from validated citation records. Text fields
are rendered as literal text with the fewest escapes, plus validated inline
`$...$` math and emphasis, with multiline prose folded into one cited block. See
[Markdown metadata and rendering](MARKDOWN_METADATA.md) for the content policy,
YAML string serialization, alias ownership, and final article checks.

Vault source copies use the readable immutable name
`<display name> (<first 12 hex digits of SHA-256>).<extension>` under the
configured `vault.source_directory`. Copies made by earlier releases, named
`<source_id>-<source_version_id>.<extension>`, keep being used when they exist.
PDF footnotes append `#page=<page_number>`; this keeps a citation target stable
even after a later version of the same logical source is imported. See
[source copies and vault maintenance](VAULT_MAINTENANCE.md).

```markdown
---
kc_schema: 1
article_id: "art_01J00000000000000000000000"
title: "Markov Chains"
aliases:
  - "Markov chain"
---

# Markov Chains

<!-- kc:managed:start id="knowledge-compiler" -->

## My working explanation

A Markov chain moves between states\. [^pg_01J00000000000000000000000]

## Key ideas

- State\: the current condition of the process\. [^pg_01J00000000000000000000000]
- Transition probability\: the chance of moving between states\. [^pg_01J00000000000000000000001]

## Related concepts

- [[Conditional Probability]] — Transitions use conditional probabilities\. [^pg_01J00000000000000000000000]

## Sources

[^pg_01J00000000000000000000000]: [Probability Notes, Week 8, p. 3](_sources/Probability%20Notes%2C%20Week%208%20%283f9a12bc0d4e%29.pdf#page=3)
[^pg_01J00000000000000000000001]: [Probability Notes, Week 8, p. 4](_sources/Probability%20Notes%2C%20Week%208%20%283f9a12bc0d4e%29.pdf#page=4)

<!-- kc:managed:end -->

## My additions

User-authored notes live here and are never overwritten.
```

## Accumulated updates

Updates deterministically retain approved blocks, relationships, and historical
citations before adding new source-grounded content. `--source` filters new
model evidence; `--regenerate` deliberately proposes complete replacement and
review lists all removed and added claims. A compiler-owned base apply-run ID
and managed-region digest guard publication, approval, and apply. Manual notes
belong outside the markers; managed edits require restoration and fresh review.
See [update semantics, revision checks, and legacy recovery](ACCUMULATED_KNOWLEDGE.md)
for the exact reconciliation and review JSON contracts.

## Task 8 review contract

Preview and apply use the same pure renderer. Approval binds exact before/after
bytes, metadata, source evidence, destination, and collision consent with the
inspected SHA-256 token. Any changed rendering requires renewed approval.
Referenced extraction pages are retained; corrections/forced retries publish
new current identities rather than rewriting citation history.
See [exact previews and provenance-preserving review](REVIEW_EXPERIENCE.md).

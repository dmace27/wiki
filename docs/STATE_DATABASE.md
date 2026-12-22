# State Database

The project state database is `.knowledge-compiler/state.sqlite`. Markdown is
the portable, user-facing artifact; SQLite stores provenance, cache state,
review state, audit history, and the local keyword index.

## Database rules

- Enable `PRAGMA foreign_keys = ON` for every connection.
- Enable WAL mode during database initialization.
- Run each migration inside a transaction. For table reconstruction, the runner
  temporarily disables foreign keys before the transaction, checks every
  reference before commit, and restores enforcement on success or failure.
- Do not alter an applied migration; create the next numbered migration.
- Store file paths relative to the project root.
- Keep page images and source files on disk; store their relative paths in
  SQLite rather than BLOBs.
- Do not store credentials or unredacted request headers.

## Tables

| Table | Purpose |
| --- | --- |
| `schema_migrations` | Applied migration versions. |
| `sources` | Logical source identity and display metadata. |
| `source_versions` | Immutable, content-hashed imported versions. |
| `source_pages` | Text/image digests, evidence revision/status, current pointer and predecessor identity. |
| `extraction_runs` | Extraction/OCR diagnostics. |
| `model_runs` | Model request metadata and validated/raw response record. Concept discovery rows use `prompt_version = concept-discovery-v1` and create no proposal. |
| `articles` | Generated concept article identity and vault location. |
| `proposals` | Pending/reviewed/applied structured changes. |
| `proposal_approvals` | Exact reviewed preview token and untracked-collision consent. |
| `proposal_evidence` | Revisions and hashes of every page supplied to generation. |
| `proposal_citations` | Evidence attached to proposed generated blocks. |
| `article_citations` | Evidence currently represented in an applied article. |
| `file_operations` | Durable commit marker for a journaled apply or restore. |
| `article_snapshots` | Exact post-apply Markdown, aliases, and vault rendering configuration. |
| `restore_runs` | Append-only from/to revision audit and pre-restore backup. |
| `apply_runs` | Vault-write revision, full/managed digests, and backup reference. |
| `proposal_update_bases` | Applied base revision, managed digest, and additive/regeneration mode. |
| `article_fts` | FTS5 search index over generated articles. |

Migration `002_proposal_review_reason.sql` adds nullable
`proposals.review_reason`. It stores an optional reviewer explanation for a
rejection without changing the immutable proposal payload.

Migration `003_source_identity.sql` removes global `source_versions.sha256`
uniqueness and adds hash/source lookup indexes. It preserves every version ID,
rowid, stored path, timestamp, page, extraction run, and citation. `rowid` order
still defines the latest revision. Multiple versions can share a hash and
`stored_path`; physical byte deduplication does not merge logical sources.
See [source identity rules](SOURCE_IDENTITY.md). The initial DDL below is
historical; apply all numbered migrations for the current schema.

Migration `004_extraction_integrity.sql` adds page revisions and image digests,
and records all selected generation evidence in `proposal_evidence`. Existing
image hashes stay NULL until an uncited version is explicitly re-extracted;
unknown hashes are diagnosed instead of silently trusted. See
[extraction integrity and concurrency](EXTRACTION_INTEGRITY.md) for upgrade,
path ownership, encoding, and race verification.

Migration `005_accumulated_updates.sql` adds managed-region digests to apply
history and trusted update-base contracts. Run identity detects intervening
applies even when content repeats. Immutable applied proposal payloads retain
the approved accumulated blocks and citations used as the next update's base.
Existing applied records require a verified full-file baseline on first update;
pending/approved updates without a captured base require fresh compilation.
See [accumulated knowledge and revision checks](ACCUMULATED_KNOWLEDGE.md).

Migration `006_review_experience.sql` preserves every page/rowid/provenance
reference while adding `is_current` and `supersedes_page_id`, with a unique
version/page index for current rows. Referenced corrections and extraction
retries create successors; historical citations continue to join the old rows.
`proposal_approvals` binds the reviewed complete rendering and collision consent.
Approval/apply match that token; revoke/reject clear unused approval snapshots.
See [review contracts and verification](REVIEW_EXPERIENCE.md).

Migration `007_durable_apply.sql` adds filesystem commit markers, exact post-apply
snapshots, restore audit records and `articles.current_apply_run_id`. Migration
backfills the active pointer but never fabricates unavailable historical bytes.
Apply/restore publication updates the pointer and normalized citations/FTS in
one FULL-synchronous SQLite transaction. Accumulation uses this active pointer
rather than assuming the latest apply row remains active after a restore.
The private filesystem journal is published before mutation, and project-open
recovery checks its SQLite commit marker to choose rollback versus cleanup.

Migration `008_extraction_review_override.sql` records each page's extraction
method and explicit review policy independently from its reviewed status.
Existing native and unreviewed OCR rows retain their known method. Older
reviewed rows keep their review and record the method as unknown.
See [durable apply, recovery and reviewed restoration](APPLY_RECOVERY.md).

Migration `010_handwritten_sources.sql` adds `sources.handwritten`, default 0.
It belongs to the source, so every later revision inherits it. Import and
extraction require this migration.

Migration `011_blank_pages.sql` allows the `source_pages.text_status` value
`blank`. It rebuilds the table, as migration 006 did, and keeps every row and
reference. Pages that already failed are not reclassified. Extraction requires
this migration.

Migration `012_readable_search_bodies.sql` converts `article_fts.body` entries
that still hold an article's raw Markdown to its readable body text, so
frontmatter, ownership markers, footnotes, and escapes stop matching searches.
The SQL calls `kc_searchable_text()`, which the migration runner registers on
its connection and which wraps `domain::searchable_text`, the conversion apply
and restore use. Only entries containing an ownership start marker are
converted; the conversion removes that marker, so no entry is converted twice.
Article files, titles, aliases, article IDs, and vault paths are unchanged.
The migration reads only the stored index, never the vault, so an article
edited in Obsidian since its last apply keeps the text it was applied with.

## Initial migration

Save this as `migrations/001_initial.sql` when implementation begins.

```sql
PRAGMA foreign_keys = ON;
PRAGMA journal_mode = WAL;

CREATE TABLE schema_migrations (
  version INTEGER PRIMARY KEY,
  applied_at TEXT NOT NULL
);

CREATE TABLE sources (
  source_id TEXT PRIMARY KEY,
  display_name TEXT NOT NULL,
  source_kind TEXT NOT NULL
    CHECK (source_kind IN ('pdf', 'markdown', 'text')),
  created_at TEXT NOT NULL,
  archived_at TEXT
);

CREATE TABLE source_versions (
  source_version_id TEXT PRIMARY KEY,
  source_id TEXT NOT NULL REFERENCES sources(source_id),
  sha256 TEXT NOT NULL UNIQUE,
  original_filename TEXT NOT NULL,
  stored_path TEXT NOT NULL,
  media_type TEXT NOT NULL,
  byte_size INTEGER NOT NULL CHECK (byte_size >= 0),
  imported_at TEXT NOT NULL
);

CREATE TABLE source_pages (
  page_id TEXT PRIMARY KEY,
  source_version_id TEXT NOT NULL
    REFERENCES source_versions(source_version_id),
  page_number INTEGER NOT NULL CHECK (page_number >= 1),
  image_path TEXT,
  text TEXT NOT NULL DEFAULT '',
  text_status TEXT NOT NULL
    CHECK (text_status IN ('native', 'ocr_unreviewed', 'reviewed', 'failed')),
  text_sha256 TEXT NOT NULL,
  UNIQUE (source_version_id, page_number)
);

CREATE TABLE extraction_runs (
  run_id TEXT PRIMARY KEY,
  source_version_id TEXT NOT NULL
    REFERENCES source_versions(source_version_id),
  extractor_name TEXT NOT NULL,
  extractor_version TEXT,
  ocr_provider TEXT,
  status TEXT NOT NULL
    CHECK (status IN ('running', 'completed', 'failed')),
  started_at TEXT NOT NULL,
  completed_at TEXT,
  error_message TEXT
);

CREATE TABLE articles (
  article_id TEXT PRIMARY KEY,
  title TEXT NOT NULL COLLATE NOCASE UNIQUE,
  slug TEXT NOT NULL UNIQUE,
  vault_path TEXT NOT NULL UNIQUE,
  content_sha256 TEXT,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL
);

CREATE TABLE model_runs (
  run_id TEXT PRIMARY KEY,
  provider TEXT NOT NULL,
  model TEXT NOT NULL,
  prompt_version TEXT NOT NULL,
  request_sha256 TEXT NOT NULL,
  response_json TEXT,
  status TEXT NOT NULL
    CHECK (status IN ('completed', 'invalid_response', 'failed')),
  started_at TEXT NOT NULL,
  completed_at TEXT,
  error_message TEXT
);

CREATE TABLE proposals (
  proposal_id TEXT PRIMARY KEY,
  article_id TEXT REFERENCES articles(article_id),
  model_run_id TEXT REFERENCES model_runs(run_id),
  operation TEXT NOT NULL
    CHECK (operation IN ('create_article', 'update_article')),
  payload_json TEXT NOT NULL,
  status TEXT NOT NULL
    CHECK (status IN ('pending', 'approved', 'rejected', 'applied', 'superseded')),
  created_at TEXT NOT NULL,
  reviewed_at TEXT,
  applied_at TEXT
);

CREATE TABLE proposal_citations (
  proposal_id TEXT NOT NULL REFERENCES proposals(proposal_id),
  section_key TEXT NOT NULL,
  block_index INTEGER NOT NULL CHECK (block_index >= 0),
  page_id TEXT NOT NULL REFERENCES source_pages(page_id),
  start_char INTEGER NOT NULL CHECK (start_char >= 0),
  end_char INTEGER NOT NULL CHECK (end_char > start_char),
  quote TEXT NOT NULL,
  PRIMARY KEY (proposal_id, section_key, block_index, page_id, start_char)
);

CREATE TABLE article_citations (
  article_id TEXT NOT NULL REFERENCES articles(article_id),
  section_key TEXT NOT NULL,
  block_index INTEGER NOT NULL,
  page_id TEXT NOT NULL REFERENCES source_pages(page_id),
  PRIMARY KEY (article_id, section_key, block_index, page_id)
);

CREATE TABLE apply_runs (
  apply_run_id TEXT PRIMARY KEY,
  proposal_id TEXT NOT NULL UNIQUE REFERENCES proposals(proposal_id),
  article_id TEXT NOT NULL REFERENCES articles(article_id),
  previous_content_sha256 TEXT,
  new_content_sha256 TEXT NOT NULL,
  backup_path TEXT,
  applied_at TEXT NOT NULL
);

CREATE VIRTUAL TABLE article_fts USING fts5(
  article_id UNINDEXED,
  title,
  aliases,
  body,
  tokenize = 'unicode61 remove_diacritics 2'
);
```

## Indexing and lifecycle

- Update `article_fts` only after a successful atomic Markdown write. Its
  `body` is `domain::searchable_text` of the article, not the raw Markdown.
- A proposal is immutable after creation. Create a new proposal rather than
  editing its payload.
- Extraction corrections update uncited current rows with a new revision/hash;
  referenced rows remain unchanged and receive a linked current successor.
- Forced extraction retains old referenced rows/images, with one current page
  per version/page number. New generation selects current rows only.
- Approval records a preview token and collision consent; revocation returns
  unused approved work to pending, while rejection accepts pending/approved work.
- Proposal rejection records `reviewed_at` and optional `review_reason`; it
  never changes an article or vault file.
- `proposal_citations` are created transactionally with the proposal.
- `article_citations` are replaced transactionally with a successful apply.
- Retained source bytes and version rows are immutable. New imports always get
  new source IDs; revisions require an explicit source ID. Repeating current
  bytes is idempotent; changed or historical bytes create a new latest version
  and separate page rows on extraction. Retained bytes may be shared.
- Archiving a source does not delete its shared retained files or evidence.
  Any future cleanup must check all version references before removing bytes.
- A completed model run stores only its strictly validated proposal JSON.
  Invalid model output is replaced by a redacted SHA-256/size diagnostic;
  transport error bodies, prompts, evidence text, URLs, and headers are not
  persisted in `model_runs`.
- Step 1C writes `model_runs` only. A pending `proposals` row is created later
  and transactionally by the compiler after all compiler-level checks pass.

-- Allow the page status 'blank': extraction found a page with nothing on it.
-- SQLite cannot change a CHECK constraint, so rebuild the table. Every row ID,
-- page ID, and column value is kept, because citations refer to them.
CREATE TABLE source_pages_rebuilt (
  page_id TEXT PRIMARY KEY,
  source_version_id TEXT NOT NULL REFERENCES source_versions(source_version_id),
  page_number INTEGER NOT NULL CHECK (page_number >= 1),
  image_path TEXT,
  text TEXT NOT NULL DEFAULT '',
  text_status TEXT NOT NULL
    CHECK (text_status IN ('native','ocr_unreviewed','reviewed','failed','blank')),
  text_sha256 TEXT NOT NULL,
  evidence_revision INTEGER NOT NULL DEFAULT 0 CHECK (evidence_revision >= 0),
  image_sha256 TEXT,
  is_current INTEGER NOT NULL DEFAULT 1 CHECK (is_current IN (0,1)),
  supersedes_page_id TEXT REFERENCES source_pages(page_id),
  extraction_method TEXT NOT NULL DEFAULT 'unknown'
    CHECK (extraction_method IN ('unknown', 'native', 'ocr')),
  require_review INTEGER NOT NULL DEFAULT 0 CHECK (require_review IN (0, 1)),
  force_ocr INTEGER NOT NULL DEFAULT 0 CHECK (force_ocr IN (0, 1))
);
INSERT INTO source_pages_rebuilt
  (rowid,page_id,source_version_id,page_number,image_path,text,text_status,text_sha256,evidence_revision,
   image_sha256,is_current,supersedes_page_id,extraction_method,require_review,force_ocr)
SELECT rowid,page_id,source_version_id,page_number,image_path,text,text_status,text_sha256,evidence_revision,
  image_sha256,is_current,supersedes_page_id,extraction_method,require_review,force_ocr
FROM source_pages ORDER BY rowid;
DROP TABLE source_pages;
ALTER TABLE source_pages_rebuilt RENAME TO source_pages;
CREATE UNIQUE INDEX current_source_page ON source_pages(source_version_id,page_number) WHERE is_current = 1;
CREATE INDEX source_page_history ON source_pages(source_version_id,page_number);

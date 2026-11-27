-- An extraction method can remain known after a human accepts or edits text.
-- Older reviewed rows do not reliably identify their original method.
ALTER TABLE source_pages ADD COLUMN extraction_method TEXT NOT NULL DEFAULT 'unknown'
  CHECK (extraction_method IN ('unknown', 'native', 'ocr'));
ALTER TABLE source_pages ADD COLUMN require_review INTEGER NOT NULL DEFAULT 0
  CHECK (require_review IN (0, 1));

UPDATE source_pages SET extraction_method = 'native' WHERE text_status = 'native';
UPDATE source_pages SET extraction_method = 'ocr' WHERE text_status = 'ocr_unreviewed';

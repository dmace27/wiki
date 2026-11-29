-- Keep the decision to bypass embedded text on retries of this source version.
ALTER TABLE source_pages ADD COLUMN force_ocr INTEGER NOT NULL DEFAULT 0
  CHECK (force_ocr IN (0, 1));

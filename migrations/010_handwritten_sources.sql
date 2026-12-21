-- Handwriting is a property of the logical source, so later revisions inherit
-- it. Extraction then ignores embedded text, uses OCR, and requires review.
ALTER TABLE sources ADD COLUMN handwritten INTEGER NOT NULL DEFAULT 0
  CHECK (handwritten IN (0, 1));

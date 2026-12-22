-- Index the readable article body instead of raw Markdown. Older releases
-- stored the whole file, so frontmatter, ownership markers, footnotes, and
-- escape backslashes were searchable and showed up in excerpts.
--
-- kc_searchable_text() is registered by the migration runner and is the same
-- domain::searchable_text conversion that apply and restore use. Only rows
-- that still hold raw Markdown are converted: every applied article contains
-- exactly one ownership start marker, and the conversion removes it, so the
-- update never converts a row twice. Titles, aliases, article IDs, article
-- files, and vault paths are not touched.
UPDATE article_fts
SET body = kc_searchable_text(body)
WHERE instr(body, '<!-- kc:managed:start ') > 0;

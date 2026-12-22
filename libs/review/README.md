# Review library

The terminal review service inspects current extraction pages, verifies their
images/text, previews a correction's diff without recording it, accepts OCR
text unchanged, and records corrections, optionally bound to an inspected
draft's text hash. Referenced
pages are immutable; corrections create current successors with retained
predecessor identities. Default-viewer opening uses verified absolute argv
with an injectable runner.

Proposal review joins exact citation evidence and the read-only vault preview
capability. It cannot write articles. The pure renderer is shared with apply;
show/preview are read-only, while approval/revoke/reject change only review state.
Rejected/superseded history does not block future extraction correction.

```bash
kc review extraction SOURCE_ID --page 3 --open-image
kc review extraction SOURCE_ID --page 3 --accept
kc review extraction SOURCE_ID --page 3 --text-file corrected-page.txt
kc review extraction SOURCE_ID --page 3 --draft-out page-3.txt
kc review extraction SOURCE_ID --page 3 --text-file page-3.txt --expect-text-sha256 DRAFT_SHA256 --preview
kc proposal show PROPOSAL_ID
kc proposal approve PROPOSAL_ID --preview PREVIEW_SHA256
kc proposal revoke PROPOSAL_ID
kc proposal reject PROPOSAL_ID --reason "Found an extraction error"
```

See [exact preview, JSON, correction history, and verification](../../docs/REVIEW_EXPERIENCE.md).

`batch_correction.cpp` exports pending pages to a folder and submits the edited
files. It stores nothing itself: the manifest supplies the page ID and draft
hash that `correct_page_text` checks for each page. It also saves a vision
model's suggested transcriptions beside the drafts. A suggestion is recorded in
the manifest only, and reaches the database when the reviewer accepts its page.

`suggestion_check.cpp` compares a suggestion with the OCR draft. It flags lines
whose digits or comparison signs the draft lacks, symbols OCR read in the other
order, words OCR read nothing like, and OCR lines the suggestion lacks. A
weighted edit distance that knows usual OCR confusions places each line on the
OCR text. Fixed work limits bound its time and memory for texts of any size, and
`UncheckedParts` reports what they left out. The file also recognizes
suggestions that are only `[illegible]` and renders `review.html`. It
is pure: it reads and writes no files.

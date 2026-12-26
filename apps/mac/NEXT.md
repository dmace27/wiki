# Mac app verification

The December 25 implementation is on `feat/mac-app`. The December 26 follow-up
addresses all seven findings from the first review. See [STATUS.md](../../STATUS.md)
for measurements and test results.

## Behavior to preserve

- New articles reuses verified file digests within a request. The owner and
  expected digest are checked for every reference. Approval and publication
  still verify evidence independently. Returning to the app refreshes project
  status. Use **Check again** after moving a conflicting file.
- An open page keeps its displayed text until the user accepts a new
  transcription. A suggestion takes precedence over an OCR failure notice.
  Drafts on checked pages bring the user back to Pages before writing.
- The note shows individual transcription and writing failures. Stop suppresses
  follow-up work. Stopping the first read discards that unfinished reading.
- Reimporting a typed PDF as handwriting starts a fresh read unless pages
  were already checked. Interrupted conversions can be resumed on reopening.
- Missing settings lead to setup. Invalid settings and incompatible project
  versions show the engine error.
- A manually typed concept needs matching page text. A discovered concept
  uses its recorded pages. The CLI keeps its explicit source override.

## Further checks

Before relying on the app for an entire course, try a copy of a representative
notebook and compare the article's claims with the cited pages. Lexical matching
cannot establish that a citation supports a claim. It can also miss a synonym.

Manual checks still useful on a Mac include VoiceOver, notification delivery,
Finder drops, trackpad zoom, and opening the target file in Obsidian. The
automated workflow uses invented notes and writes to a disposable vault.

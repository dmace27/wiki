# Mac app: where it stands and what's next

Paused December 25, 2026 on `feat/mac-app`. Nothing is pushed. The worker
branches `mac/engine`, `mac/pages`, `mac/richtext`, and `mac/articles` are all
merged here.

**State:** every screen is built and runs on the real engine. An independent
review of `eea30ba` found the seven problems below. None is fixed yet, so don't
rely on the app for real notes until they are.

## Fix first

Paths are relative to `Sources/AppCore` unless they start with `libs/`.
"Reproduced" and "read only" are the reviewer's words for how each was confirmed.

1. **New articles is very slow with a large scan.** With a 121 MB, 40-page PDF:
   78 s to load 9 articles, 20 s to add one. The whole PDF is hashed again for
   every citation. Page opens and saves wait behind it, and quitting waits only
   10 s, so an add or discard could be lost (that part is read only).
   `libs/review/src/review_service.cpp:675` and `:496`,
   `libs/vault/src/vault_writer.cpp:644`, `:667`, `:811`, `:833`,
   `Engine/Engine.swift:31`, `Articles/ArticleInbox.swift:345`,
   `Articles/NewArticlesScreen.swift:39` (reloads whenever the app activates).
   Hash each file once per call, and don't reload on activation.
2. **The text can change just before "Looks right" saves it.** A transcription
   that arrives on the open page replaces the text without notice, so unread
   words are saved as checked. Reproduced. `Pages/PageEdit.swift:117`. On the
   open page, always show the existing "better transcription" offer.
3. **Failed articles and transcriptions are silent**, and the notification can
   say "New articles are ready" when all failed. Reproduced, except the
   notification. `Model/Jobs.swift:94`, `Model/AppModel.swift` (`finished`).
   Show failed items in the note's failure bar, and make `DemoTransport` able
   to fail one.
4. **An unsaved edit on a checked page is easy to forget.** The note says "all
   checked" and offers to write articles from the old text. The draft is still
   on disk. Reproduced. `Shell/NoteScreen.swift:25`. Count drafts as needing
   the user.
5. **A page with a transcription can say it couldn't be read**, which also
   hides the "Compare every line" warning. Reproduced with altered demo data.
   `Pages/PageReviewScreen.swift:141`. Show that message only when there is no
   suggestion.
6. **Adding a typed PDF again as handwritten doesn't read it again**, and says
   nothing. Reproduced. `Model/AppModel.swift` (`importFiles`),
   `Shell/NoteScreen.swift:65`.
7. **A damaged or newer project looks like first launch.** Reproduced for a
   damaged `kc.json`. `Shell/Welcome.swift:21`, `:46`. "No project here" needs
   its own error code; otherwise show the engine's message.

## Then

Reproduced:

- Find concepts jumps to Pages while it runs (`Shell/NoteScreen.swift:26`).
- The app dies if the helper exits before reading a large request. Unlikely in
  practice. Set `F_SETNOSIGPIPE` (`Engine/LiveTransport.swift:65`).
- Typed Markdown notes leave the image half of Pages empty.

Read only:

- Stopping a first read loses its finished pages, though the app says they are
  kept (`Shell/NoteScreen.swift:45`, `Shell/App.swift:107`).
- One extra Command-Return after the last page can start a model job
  (`Shell/ConceptsPane.swift:36`, `:73`).
- Pages checked during transcription still go to the model
  (`libs/review/src/batch_correction.cpp:443`).
- Waiting for Ollama to open shares the queue with page saves
  (`Model/Ollama.swift`).
- Settings keeps the old project's models after "Open another".
- Stop can be ignored just as reading finishes (`Model/AppModel.swift`, `finished`).
- The article diff doesn't mark changes only to list markers, checkboxes,
  heading level, frontmatter, or comments.
- `%` inside article math is drawn here, but Obsidian treats it as a comment.
- `PageText.split` breaks lines on more characters than the C++ side, which
  could shift the doubtful-line marks.
- Errors saving a page the user has left don't name it; "1 pages" appears.

## To decide

A typed concept the notes don't cover still gets an article: "Exam preparation"
came out as generic advice citing an unrelated page, and counted as valid.
Refusing a title when no page matches would fix it, but also changes `kc`.

## Checked so far

- C++: dev suite 289/289, sanitized suite 289/289 at `7b54494`. Only Swift and
  docs changed since.
- Swift: 109/109 at `c5f9e4f`. Run `./test.sh`.
- Real models: `LiveWorkflowTests` took an invented 2-page handwritten PDF to an
  article in a vault in 59 s. It has not been rerun since the last merges.
- Release app with 60 invented 300 dpi pages: 0.23 s of CPU to launch, 64 MB
  with one page open, 104 MB after paging through all, 0.2% CPU or less idle.
  The page screen reached about 170 MB at 3x zoom in a debug build.
- Not checked: VoiceOver by ear, notifications, drag and drop, pinch zoom,
  opening Obsidian, GPU use, and real notes.

Afterwards: a second review of the fixes, rerun everything above, and bring
`STATUS.md` up to date (it still describes December 21).

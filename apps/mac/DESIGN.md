# Knowledge Compiler for Mac: design spec

This file decides how the app looks, moves, and reads. Read it before any UI work.
Tokens are exact. If you need a value that isn't here, use the nearest token.

## What the app is for

One person turns their own notes into linked Obsidian articles, daily or weekly.
A local model already uses most of the Mac, so the app must be nearly free to run.

At a glance the user should know: What needs me? What is it doing? Where do I click?

- **Quiet notes, loud signals.** Everything is neutral. Color means "do something".
- **One next step.** Each screen has at most one filled blue button, and it is
  always the next thing to do.
- **The page is the product.** Checking a page puts the handwriting and the text
  side by side, as large as the window allows. Everything else steps back.
- **Flat planes, heavy type.** Weight and size make hierarchy, not boxes.
- When a rule doesn't cover a case, choose the option with fewer things on screen.

## Words

The interface never uses the engine's words.

| Engine | Say |
| --- | --- |
| source | notes (one imported file) |
| extract, OCR | read |
| pending review | to check |
| suggestion | nothing: it is just the page's text |
| compile | write |
| proposal | new article, or "changes to" an article |
| approve and apply | add to vault |
| reject | discard |
| evidence, citation | source page |

Sentence case everywhere, never all caps. Buttons name the result: "Add to
vault", never "OK". Errors say what failed and what to do next, in one or two
sentences. Empty states are one short line and at most one button. If the
interface is clear without a sentence, delete the sentence.

## Color

Harbor: cool blue-gray neutrals and one blue. Light and dark are equal themes.
Use `Theme` tokens, never raw values.

| Token | Light | Dark | Use |
| --- | --- | --- | --- |
| canvas | #F3F5F8 | #0E1218 | window, behind page images |
| surface | #FFFFFF | #171D26 | sidebar, text column, article |
| hover | #EAEEF4 | #212A36 | hovered or selected row |
| border | #D9DFE8 | #2B3543 | where two planes meet |
| text | #131A24 | #EBF0F7 | |
| muted | #596474 | #98A4B5 | supporting facts |
| primary | #1F5FC4 | #7DB0FF | the next step, links, focus |
| onPrimary | #FFFFFF | #0E1218 | |
| check | #946000 | #E8B04B | amber: needs your eyes |
| ready | #157A5B | #5CCB9F | green: new and waiting for a yes |
| failed | #CB3F27 | #FF8168 | coral: went wrong |

Tints for highlighted text are the same color at 14% (light) or 20% (dark).
Never rely on color alone: words or an icon say the same thing.

## Type

Figtree for everything. SF Mono only for LaTeX source while editing.

- title: 26, weight 800, tracking -0.5. One per screen.
- heading: 16, weight 700
- body: 14, weight 400. strong: 14, weight 600
- caption: 12, muted. Nothing is smaller.
- reading: 16, line height 1.55, at most 68 characters wide. Article text.

Use tabular figures for counts that change.

## Layout

- Window: 1180x760 by default, 900x600 at least. No system toolbar; the title bar
  is hidden and content reaches the top. Keep 28pt clear at the top left for the
  traffic lights.
- Sidebar: 248 wide, surface, with a 1pt border on its right edge.
- 4pt spacing scale: 4, 8, 12, 16, 24, 40.
- Prefer space to a divider, and a divider to a box. Never a box inside a box.
- Controls use a 8pt radius, popovers and sheets 12pt. Planes have square corners.

## Controls

- `Button` styles: `.primary` (filled blue, one per screen), `.quiet` (text with
  a hover fill). There is no third style. Destructive actions live in a menu.
- Icons: SF Symbols, regular weight, one color.
- Every icon-only button has a `.help` tooltip that includes its shortcut, and
  an accessibility label.
- Everything works from the keyboard. Focus is a 2pt primary outline.

## Motion

Motion only answers the user: 120ms ease-out for state, 200ms for a panel.
Respect Reduce Motion. Nothing moves on its own.

## Performance rules

These are requirements, not goals.

- **Idle means idle:** 0.0% CPU and GPU when nothing is running. No timers, no
  repeating animations, no `TimelineView`, no polling.
- No web views. No blur, material, vibrancy, or shadows behind scrolling content.
- Decode page images at the size shown, off the main thread, in a bounded cache.
- Lists are lazy. Never build 60 pages of views to show one.
- Engine calls never run on the main thread.
- Long work runs in the helper process at utility priority, one job at a time.
- Memory: under 150 MB with a 60-page notebook open.

## Privacy

Never commit or publish real notes or screenshots of them. Use `--demo`.

## Working on the app

- `source env.sh && swift build` compiles the interface. `swift test` runs its tests.
- `./snap.sh out.png --screen note:nt_prob8 --appearance dark` draws a demo screen
  to a file without touching the display. Check every screen in light and dark,
  at 1180x760 and 900x600, with `--demo empty`, `normal`, and `large`.
- `ENGINE.md` is the contract with the C++ side. Change it, `Types.swift`, and
  `DemoTransport.swift` together.

import Foundation

/// What happened to a block or a run of text between two versions.
enum Change: Hashable { case same, added, removed }

/// An article merged with its earlier version, for reading what a change does.
struct ArticleDiff {
  struct Part {
    var block: Block
    /// The change to the block as a whole.
    var change: Change
    /// The block's text in runs, when only some of its words changed.
    var runs: [(change: Change, inlines: [Inline])]
    var isChanged: Bool { change != .same || runs.contains { $0.change != .same } }
  }
  private(set) var parts: [Part] = []

  init(from before: [Block], to after: [Block]) {
    var removed: [Block] = [], added: [Block] = []
    for step in Self.align(before, after) {
      switch step {
      case .removed(let index): removed.append(before[index])
      case .added(let index): added.append(after[index])
      case .same(_, let index):
        close(&removed, &added)
        parts.append(Part(block: after[index], change: .same, runs: []))
      }
    }
    close(&removed, &added)
  }

  /// Matches rewritten blocks with what they replace; the rest was added or removed whole.
  private mutating func close(_ removed: inout [Block], _ added: inout [Block]) {
    var nextOld = 0, nextNew = 0
    // Between two matches the old text goes first, then what came instead.
    func whole(_ old: ArraySlice<Block>, _ new: ArraySlice<Block>) -> [Part] {
      old.map { Part(block: $0, change: .removed, runs: []) } + new.map { Part(block: $0, change: .added, runs: []) }
    }
    for index in added.indices {
      guard let match = (nextOld..<removed.count).first(where: { Self.isRewrite(removed[$0], added[index]) }) else { continue }
      parts += whole(removed[nextOld..<match], added[nextNew..<index])
      parts.append(Part(block: added[index], change: .same, runs: Self.words(removed[match], added[index])))
      nextOld = match + 1
      nextNew = index + 1
    }
    parts += whole(removed[nextOld...], added[nextNew...])
    removed = []
    added = []
  }

  /// The same kind of block with at least half its words in common.
  private static func isRewrite(_ old: Block, _ new: Block) -> Bool {
    switch (old.kind, new.kind) {
    case (.title, .title), (.heading, .heading), (.paragraph, .paragraph), (.item, .item), (.note, .note): break
    default: return false
    }
    // Word-level edits cannot express changes to markers or heading levels.
    guard old.kind == new.kind, old.indent == new.indent, old.quote == new.quote else { return false }
    let first = tokens(old.inlines).filter(\.isWord), second = tokens(new.inlines).filter(\.isWord)
    guard !first.isEmpty, !second.isEmpty else { return false }
    var counts = Dictionary(first.map { ($0, 1) }, uniquingKeysWith: +)
    var shared = 0
    for word in second where counts[word, default: 0] > 0 { counts[word]! -= 1; shared += 1 }
    return shared * 2 >= max(first.count, second.count)
  }

  /// The new block's text with what was taken out still in place.
  private static func words(_ old: Block, _ new: Block) -> [(change: Change, inlines: [Inline])] {
    let first = tokens(old.inlines), second = tokens(new.inlines)
    var runs: [(change: Change, inlines: [Inline])] = []
    // Neighboring changes are collected, so a rewritten phrase reads as one old
    // phrase and one new one instead of alternating word by word.
    var removed: [Inline] = [], added: [Inline] = [], spaces: [Inline] = []
    func close() {
      let hasGap = removed.last?.isSpace == true
      if hasGap { removed.removeLast() }
      if let last = added.last, last.isSpace, spaces.isEmpty { spaces = [last]; added.removeLast() }
      if !removed.isEmpty { runs.append((.removed, removed)) }
      if !added.isEmpty {
        // The old words and the new ones shouldn't run together.
        if !removed.isEmpty { runs.append((.same, [Inline(kind: .text(hasGap ? " " : "\u{202F}"))])) }
        runs.append((.added, added))
      }
      if !spaces.isEmpty { runs.append((.same, spaces)) }
      removed = []; added = []; spaces = []
    }
    /// A space both versions share belongs to the phrase around it.
    func join() { removed += removed.isEmpty ? [] : spaces; added += added.isEmpty ? [] : spaces; spaces = [] }
    for step in align(first, second) {
      switch step {
      case .removed(let index): join(); removed.append(first[index])
      case .added(let index): join(); added.append(second[index])
      case .same(_, let index):
        let token = second[index]
        if token.isSpace, !(removed.isEmpty && added.isEmpty) { spaces.append(token); continue }
        close()
        if runs.last?.change == .same { runs[runs.count - 1].inlines.append(token) } else { runs.append((.same, [token])) }
      }
    }
    close()
    return runs
  }

  /// Words, spaces, and punctuation as separate inlines; formulas and citations whole.
  private static func tokens(_ inlines: [Inline]) -> [Inline] {
    inlines.flatMap { inline -> [Inline] in
      guard case .text(let text) = inline.kind else { return [inline] }
      var pieces: [String] = []
      var last: Int?
      for character in text {
        let kind = character.isWhitespace ? 0 : character.isLetter || character.isNumber || "'’-".contains(character) ? 1 : 2
        if kind == last, kind != 2 { pieces[pieces.count - 1].append(character) } else { pieces.append(String(character)) }
        last = kind
      }
      return pieces.map { Inline(kind: .text($0), style: inline.style, link: inline.link) }
    }
  }

  private enum Step { case same(Int, Int), removed(Int), added(Int) }

  private static func align<Element: Hashable>(_ old: [Element], _ new: [Element]) -> [Step] {
    let difference = new.difference(from: old)
    let removed = Set(difference.removals.map { change -> Int in if case .remove(let at, _, _) = change { return at }; return -1 })
    let added = Set(difference.insertions.map { change -> Int in if case .insert(let at, _, _) = change { return at }; return -1 })
    var steps: [Step] = [], first = 0, second = 0
    while first < old.count || second < new.count {
      if first < old.count, removed.contains(first) { steps.append(.removed(first)); first += 1 }
      else if second < new.count, added.contains(second) { steps.append(.added(second)); second += 1 }
      else { steps.append(.same(first, second)); first += 1; second += 1 }
    }
    return steps
  }
}

extension Inline {
  fileprivate var isSpace: Bool {
    if case .text(let text) = kind { return text.allSatisfy(\.isWhitespace) }
    return false
  }
  /// Whether it says something, unlike a space or a comma.
  fileprivate var isWord: Bool {
    if case .text(let text) = kind { return text.contains { $0.isLetter || $0.isNumber } }
    return kind != .lineBreak
  }
}

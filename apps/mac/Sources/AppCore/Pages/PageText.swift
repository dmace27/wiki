import Foundation

/// A place in a page's text. Offsets count UTF-16 units, as AppKit does.
struct TextPoint: Comparable, Hashable, Sendable {
  var line: Int
  var offset: Int
  static func < (a: Self, b: Self) -> Bool { (a.line, a.offset) < (b.line, b.offset) }
}

/// A caret or selection. `head` is the end that moves when Shift is held.
struct TextSpan: Hashable, Sendable {
  var anchor: TextPoint
  var head: TextPoint
  init(_ anchor: TextPoint, _ head: TextPoint) { self.anchor = anchor; self.head = head }
  init(caret: TextPoint) { self.init(caret, caret) }
  var start: TextPoint { min(anchor, head) }
  var end: TextPoint { max(anchor, head) }
  var lines: ClosedRange<Int> { start.line...end.line }
}

/// The text of one page as lines, each carrying its own doubt. Keeping a doubt
/// on its line, not on a line number, is what lets it follow edits above it.
struct PageText: Equatable, Sendable {
  struct Doubt: Equatable, Sendable {
    var reasons: [String]
    var readAs: [String]
  }
  struct Line: Equatable, Sendable {
    var text: String
    var doubt: Doubt?
  }

  /// Never empty: a blank page is one empty line.
  private(set) var lines: [Line]

  init(_ text: String, flags: [Page.Flag] = []) {
    lines = Self.split(text).map { Line(text: $0) }
    for flag in flags where lines.indices.contains(flag.line - 1) {
      lines[flag.line - 1].doubt = Doubt(reasons: flag.reasons, readAs: flag.readAs)
    }
  }

  /// Every kind of line break becomes "\n", so lines mean the same thing here
  /// and in the text view.
  static func split(_ text: String) -> [String] {
    var plain = text.replacingOccurrences(of: "\r\n", with: "\n")
    for other in ["\r", "\u{2028}", "\u{2029}", "\u{85}", "\u{0B}", "\u{0C}"] {
      plain = plain.replacingOccurrences(of: other, with: "\n")
    }
    return plain.components(separatedBy: "\n")
  }

  var string: String { lines.map(\.text).joined(separator: "\n") }
  var isBlank: Bool { lines.allSatisfy { $0.text.allSatisfy(\.isWhitespace) } }
  var flags: [Page.Flag] {
    lines.enumerated().compactMap { index, line in
      line.doubt.map { Page.Flag(line: index + 1, reasons: $0.reasons, readAs: $0.readAs) }
    }
  }
  var doubtCount: Int { lines.count { $0.doubt != nil } }

  /// The next doubtful line after `line`, wrapping around to the first.
  func nextDoubt(after line: Int?) -> Int? {
    let doubtful = lines.indices.filter { lines[$0].doubt != nil }
    return doubtful.first { $0 > (line ?? -1) } ?? doubtful.first
  }

  func clamp(_ point: TextPoint) -> TextPoint {
    let line = min(max(point.line, 0), lines.count - 1)
    return TextPoint(line: line, offset: min(max(point.offset, 0), lines[line].text.utf16.count))
  }

  /// Replace whole lines. Lines that come out unchanged at either end keep their
  /// doubts. Between them, old and new lines pair up in order, and doubts from
  /// joined lines gather on the last one.
  mutating func replace(_ range: ClosedRange<Int>, with texts: [String]) {
    let old = Array(lines[range])
    var fresh = texts.map { Line(text: $0) }
    var head = 0
    while head < min(old.count, fresh.count), old[head].text == fresh[head].text {
      fresh[head].doubt = old[head].doubt
      head += 1
    }
    var tail = 0
    while tail < min(old.count, fresh.count) - head,
      old[old.count - 1 - tail].text == fresh[fresh.count - 1 - tail].text {
      fresh[fresh.count - 1 - tail].doubt = old[old.count - 1 - tail].doubt
      tail += 1
    }
    let lastNew = fresh.count - 1 - tail
    if head <= lastNew {
      for index in head..<(old.count - tail) {
        guard let doubt = old[index].doubt else { continue }
        let target = min(index, lastNew)
        if fresh[target].text.isEmpty { continue }
        var merged = fresh[target].doubt ?? Doubt(reasons: [], readAs: [])
        merged.reasons += doubt.reasons.filter { !merged.reasons.contains($0) }
        merged.readAs += doubt.readAs
        fresh[target].doubt = merged
      }
    }
    lines.replaceSubrange(range, with: fresh)
  }

  /// Replace any span with text, which may hold line breaks. Returns where the
  /// caret belongs afterwards.
  mutating func replace(_ span: TextSpan, with text: String) -> TextPoint {
    let start = clamp(span.start), end = clamp(span.end)
    let before = (lines[start.line].text as NSString).substring(to: start.offset)
    let after = (lines[end.line].text as NSString).substring(from: end.offset)
    var pieces = Self.split(text)
    let caret = TextPoint(
      line: start.line + pieces.count - 1,
      offset: pieces.last!.utf16.count + (pieces.count == 1 ? start.offset : 0))
    pieces[0] = before + pieces[0]
    pieces[pieces.count - 1] += after
    replace(start.line...end.line, with: pieces)
    return caret
  }
}

extension Page {
  /// What the user starts from: the better transcription while the page is
  /// unchecked, otherwise the saved text.
  var startingText: PageText {
    if let suggestion, state == .toCheck || state == .failed {
      return PageText(suggestion.text, flags: suggestion.flags)
    }
    return PageText(text)
  }
}

/// Finds where a place in a drawn line falls in its source, so a click on drawn
/// text puts the caret where the user pointed. It only decides where the caret
/// lands; it never changes text.
func sourceOffset(ofDrawn offset: Int, in drawn: String, source: String) -> Int {
  let drawn = Array(drawn.utf16), source = Array(source.utf16)
  let formula: UInt16 = 0xFFFC, dollar: UInt16 = 0x24
  if offset >= drawn.count { return source.count }
  var place = 0, index = 0
  while index < offset {
    if drawn[index] == formula {
      // Neighboring pieces are one formula, everything between its dollar signs.
      var pieces = index
      while pieces < drawn.count, drawn[pieces] == formula { pieces += 1 }
      guard let start = source[place...].firstIndex(of: dollar) else { index = pieces; continue }
      var end = start
      while end < source.count, source[end] == dollar { end += 1 }
      while end < source.count, source[end] != dollar { end += 1 }
      while end < source.count, source[end] == dollar { end += 1 }
      // Partway through the pieces is about as far through the source.
      if offset < pieces { return start + (end - start) * (offset - index) / (pieces - index) }
      place = end
      index = pieces
    } else {
      // Skips hidden marks such as **.
      if let match = source[place...].firstIndex(of: drawn[index]) { place = match + 1 }
      index += 1
    }
  }
  return place
}

import SwiftMath

/// LaTeX that is safe to hand to SwiftMath, and what should come out of it.
///
/// SwiftMath accepts much more than it draws correctly: it leaves out `%` and
/// `~`, draws an apostrophe instead of a prime and a minus sign for a hyphen in
/// `\text`, prints the `[2pt]` of a line break, and reads `\pi*` as one unknown
/// command. The user compares this text with their handwriting, so a formula that
/// quietly lost a symbol is worse than one shown as source.
///
/// So this parser accepts only what is known to work, rewrites the rest into a
/// form that does, and lists the symbols the source contains. `MathRenderer`
/// compares that list with what was laid out. Anything unknown returns nil.
struct MathSource {
  /// The formula, rewritten for SwiftMath.
  private(set) var latex = ""
  /// Stand-ins used in `latex` for characters that must be drawn exactly as written.
  private(set) var characters: [Character: Character] = [:]
  /// The column alignment of each table, or nil where SwiftMath's default is right.
  private(set) var alignments: [[MTColumnAlignment]?] = []

  /// Symbols the formula contains, for the comparison.
  private(set) var symbols: [Character] = []
  /// Accents, radicals, rules, braces, and boxes.
  private(set) var decorations = 0
  private(set) var fractionRules = 0

  private var input: [Character]
  private var index = 0
  private var depth = 0
  private var hasRows = false

  init?(_ source: String) {
    input = Array(source)
    // No real formula is this long, and layout is recursive.
    guard input.count <= 4000 else { return nil }
    do {
      latex = try list(until: .end)
      // SwiftMath puts lines broken at the top level into a table of their own.
      if hasRows { alignments.insert(nil, at: 0) }
    } catch {
      return nil
    }
    // Nothing to draw: `$ $` or `${}$`.
    if symbols.isEmpty && decorations == 0 && fractionRules == 0 { return nil }
  }

  // MARK: Parsing

  private struct Unsupported: Error {}

  /// What closes the list being read.
  private enum Terminator: Equatable {
    case end, brace, bracket, right
    /// `&` and `\\` separate cells inside an environment.
    case environment(String)
    /// `\substack{a \\ b}` has rows but no columns.
    case rows
  }

  private var next: Character? { index < input.count ? input[index] : nil }

  private mutating func skipSpaces() {
    while let next, next.isWhitespace { index += 1 }
  }

  private mutating func take(_ character: Character) -> Bool {
    guard next == character else { return false }
    index += 1
    return true
  }

  /// Reads up to `terminator` and consumes it.
  private mutating func list(until terminator: Terminator) throws -> String {
    depth += 1
    defer { depth -= 1 }
    guard depth <= 24 else { throw Unsupported() }

    var output = ""
    // TeX rejects a second superscript or subscript on the same symbol.
    var hasSuperscript = false, hasSubscript = false
    func startSymbol() { hasSuperscript = false; hasSubscript = false }

    while let character = next {
      switch character {
      case "}":
        guard terminator == .brace || terminator == .rows else { throw Unsupported() }
        index += 1
        return output
      case "]" where terminator == .bracket:
        index += 1
        return output
      case "^":
        index += 1
        guard !hasSuperscript else { throw Unsupported() }
        hasSuperscript = true
        output += "^{\(try argument())}"
      case "_":
        index += 1
        guard !hasSubscript else { throw Unsupported() }
        hasSubscript = true
        output += "_{\(try argument())}"
      case "'", "’", "′", "″", "‴":
        // Primes, and a superscript right after them, share one script.
        guard !hasSuperscript else { throw Unsupported() }
        hasSuperscript = true
        var primes = 0
        while let mark = next, let count = ["'": 1, "’": 1, "′": 1, "″": 2, "‴": 3][mark] {
          primes += count
          index += 1
        }
        symbols += Array(repeating: "′", count: primes)
        // The top of an italic f leans into its prime.
        let gap = index > primes && input[..<(index - primes)].last == "f" ? "\\," : ""
        output += "^{" + gap + String(repeating: "\\prime ", count: primes)
        if take("^") { output += try argument() }
        output += "}"
      case "&":
        guard case .environment = terminator else { throw Unsupported() }
        index += 1
        startSymbol()
        output += "&"
      case "\\":
        let command = readCommand()
        if command == "\\" {
          // At the top level SwiftMath stacks the lines itself.
          guard terminator != .brace, terminator != .bracket, terminator != .right else { throw Unsupported() }
          startSymbol()
          skipRowSpacing()
          skipSpaces()
          // A break after the last row would add an empty one.
          if !isAtEnd(of: terminator) {
            output += "\\\\ "
            if terminator == .end { hasRows = true }
          }
          continue
        }
        if command == "end" {
          guard case .environment(let name) = terminator, try environmentName() == name else { throw Unsupported() }
          return output
        }
        if command == "right" {
          guard terminator == .right else { throw Unsupported() }
          return output
        }
        if command != "limits" && command != "nolimits" { startSymbol() }
        output += try self.command(command)
      default:
        startSymbol()
        output += try symbol()
      }
    }
    guard terminator == .end else { throw Unsupported() }
    return output
  }

  /// Whether only the terminator is left. Used right after a line break.
  private func isAtEnd(of terminator: Terminator) -> Bool {
    switch terminator {
    case .end: return next == nil
    case .rows: return next == "}"
    case .environment: return input[index...].starts(with: Array("\\end"))
    default: return false
    }
  }

  /// `\\*` and `\\[2pt]` only change the space between rows.
  private mutating func skipRowSpacing() {
    _ = take("*")
    guard next == "[", let close = input[index...].firstIndex(of: "]") else { return }
    let size = String(input[(index + 1)..<close])
    if size.wholeMatch(of: #/\s*-?[0-9.]+\s*(pt|em|ex|mm|cm|in|mu|\\baselineskip)\s*/#) != nil { index = close + 1 }
  }

  /// One argument of a command or script: a group or a single symbol.
  private mutating func argument() throws -> String {
    skipSpaces()
    guard let next else { throw Unsupported() }
    if take("{") { return try list(until: .brace) }
    if next == "\\" {
      depth += 1
      defer { depth -= 1 }
      guard depth <= 24 else { throw Unsupported() }
      let name = readCommand()
      guard !["\\", "end", "right", "limits", "nolimits"].contains(name) else { throw Unsupported() }
      return try command(name)
    }
    guard !"^_&}'".contains(next) else { throw Unsupported() }
    return try symbol()
  }

  /// The argument exactly as typed, for commands whose argument isn't math.
  private mutating func rawArgument() throws -> String {
    skipSpaces()
    guard take("{"), let close = input[index...].firstIndex(where: { "{}\\$".contains($0) }), input[close] == "}"
    else { throw Unsupported() }
    defer { index = close + 1 }
    return String(input[index..<close])
  }

  /// A command's name, without its backslash. The cursor is on the backslash.
  private mutating func readCommand() -> String {
    index += 1
    var name = ""
    while let next, next.isASCII, next.isLetter { name.append(next); index += 1 }
    if name.isEmpty, let next { name.append(next); index += 1 }
    if name == "operatorname", take("*") { name += "*" }
    return name
  }

  /// One character that isn't markup.
  private mutating func symbol() throws -> String {
    let character = input[index]
    index += 1
    if character == "{" { return "{\(try list(until: .brace))}" }
    if character.isWhitespace { return " " }
    // A space that doesn't break.
    if character == "~" { return "\\ " }
    // Obsidian treats an unescaped percent as a comment. Show the source
    // instead of rendering text that would disappear in the vault.
    if character == "%" { throw Unsupported() }
    if character == "#" {
      symbols.append(character)
      return "\\\(character)"
    }
    guard character != "$", !character.unicodeScalars.contains(where: { $0.properties.generalCategory == .control })
    else { throw Unsupported() }
    // An accented letter is one letter here, not a letter under a math accent.
    let drawn = MathEmbedding.symbol(for: character)
    if !character.isASCII && character.isLetter && drawn != String(character) { return standIn(for: character) }
    guard let drawn, !drawn.isEmpty else {
      // Invisible characters such as a zero-width space.
      if character.unicodeScalars.allSatisfy({ $0.properties.generalCategory == .format }) { return "" }
      throw Unsupported()
    }
    symbols += drawn
    return String(character)
  }

  /// Draws a character as it is, whatever it means to the parser.
  private mutating func standIn(for character: Character) -> String {
    symbols.append(character)
    if let known = characters.first(where: { $0.value == character }) { return String(known.key) }
    // Private-use characters, which nobody types.
    let standIn = Character(Unicode.Scalar(0xF100 + UInt32(characters.count))!)
    characters[standIn] = character
    return String(standIn)
  }

  // MARK: Commands

  /// Drawn as the wrong symbol by SwiftMath, or not standard LaTeX, so Obsidian would show an error.
  private static let refused: Set<String> = [
    "nleqslant", "ngeqslant", "roundimplies", "lbar", "upquote", "twoheadrightarrowtail", "questeq", "cc", "CC",
    "angstrom", "doubleprime", "tiny", "scriptsize", "footnotesize", "small", "normalsize", "large", "Large", "LARGE",
    "huge", "Huge",
  ]
  /// Written another way for SwiftMath, with the same meaning.
  private static let respelled: [String: String] = [
    "square": "Box", "dotsc": "ldots", "dotso": "ldots", "dotsb": "cdots", "dotsm": "cdots", "dotsi": "cdots",
    "hdots": "ldots", "mathellipsis": "ldots", "thinspace": ",", "medspace": ":", "thickspace": ";",
    "negthinspace": "!", "lparen": "(", "rparen": ")", "lbrack": "[", "rbrack": "]", "lt": "<", "gt": ">",
    "eth": "ð", "mathdollar": "$", "And": "&", "nobreakspace": " ", "space": " ",
  ]
  /// Symbols SwiftMath has no name for.
  private static let missing: [String: (kind: String, symbol: Character)] = [
    "triangleq": ("mathrel", "≜"), "leadsto": ("mathrel", "⇝"), "rightsquigarrow": ("mathrel", "⇝"),
    "lesssim": ("mathrel", "≲"), "gtrsim": ("mathrel", "≳"), "leqq": ("mathrel", "≦"), "geqq": ("mathrel", "≧"),
    "coloneqq": ("mathrel", "≔"), "vDash": ("mathrel", "⊨"), "Vdash": ("mathrel", "⊩"),
    "nrightarrow": ("mathrel", "↛"), "nleftarrow": ("mathrel", "↚"), "nRightarrow": ("mathrel", "⇏"),
    "rightharpoonup": ("mathrel", "⇀"), "rightharpoondown": ("mathrel", "⇁"),
    "leftharpoonup": ("mathrel", "↼"), "leftharpoondown": ("mathrel", "↽"),
    "rightleftarrows": ("mathrel", "⇄"), "rightrightarrows": ("mathrel", "⇉"), "upharpoonright": ("mathrel", "↾"),
    "smile": ("mathrel", "⌣"), "frown": ("mathrel", "⌢"), "gtrless": ("mathrel", "≷"), "lessgtr": ("mathrel", "≶"),
    "trianglelefteq": ("mathrel", "⊴"), "trianglerighteq": ("mathrel", "⊵"),
    "vartriangleleft": ("mathrel", "⊲"), "vartriangleright": ("mathrel", "⊳"),
    "Diamond": ("mathord", "◇"), "lozenge": ("mathord", "◊"), "blacktriangle": ("mathord", "▲"),
    "triangledown": ("mathord", "▽"), "bigstar": ("mathord", "★"), "sphericalangle": ("mathord", "∢"),
    "hslash": ("mathord", "ℏ"), "iddots": ("mathord", "⋰"), "copyright": ("mathord", "©"),
    "pounds": ("mathord", "£"), "P": ("mathord", "¶"), "S": ("mathord", "§"),
    "clubsuit": ("mathord", "♣"), "diamondsuit": ("mathord", "♢"), "heartsuit": ("mathord", "♡"),
    "spadesuit": ("mathord", "♠"), "natural": ("mathord", "♮"), "flat": ("mathord", "♭"), "sharp": ("mathord", "♯"),
  ]
  private static let accents: Set<String> = [
    "grave", "acute", "hat", "tilde", "bar", "breve", "dot", "ddot", "check", "mathring", "vec", "widehat", "widetilde",
    "overleftarrow", "overrightarrow", "overleftrightarrow",
  ]
  /// One argument with a line, brace, arrow, or box drawn around it.
  private static let decorating: Set<String> = [
    "overline", "underline", "overbrace", "underbrace", "underrightarrow", "underleftarrow", "underleftrightarrow",
    "boxed", "cancel", "bcancel", "xcancel",
  ]
  private static let arrows: Set<String> = [
    "xrightarrow", "xleftarrow", "xleftrightarrow", "xRightarrow", "xLeftarrow", "xLeftrightarrow", "xmapsto",
    "xhookrightarrow", "xhookleftarrow",
  ]
  /// Letter styles, and the characters each really has. Others would be drawn plain.
  private static let letterStyles: [String: (String, (Character) -> Bool)] = [
    "mathbb": ("mathbb", { $0.isASCII && ($0.isLetter || $0.isNumber) }),
    "mathcal": ("mathcal", { $0.isASCII && $0.isUppercase }),
    "mathscr": ("mathcal", { $0.isASCII && $0.isUppercase }),
    "mathfrak": ("mathfrak", { $0.isASCII && $0.isLetter }),
    "mathsf": ("mathsf", { $0.isASCII }), "mathtt": ("mathtt", { $0.isASCII }),
    "mathrm": ("mathrm", { _ in true }), "mathit": ("mathit", { _ in true }), "mathbf": ("mathbf", { _ in true }),
    "boldsymbol": ("bm", { _ in true }), "bm": ("bm", { _ in true }), "mathnormal": ("mathnormal", { _ in true }),
  ]
  private static let textStyles: [String: String] = [
    "text": "text", "textrm": "text", "textnormal": "text", "textup": "text", "mbox": "text", "hbox": "text",
    "textbf": "textbf", "textit": "textit", "emph": "textit", "textsf": "textsf", "texttt": "texttt",
  ]
  /// Delimiters each matrix environment adds.
  private static let environments: [String: String] = [
    "matrix": "", "smallmatrix": "", "pmatrix": "()", "bmatrix": "[]", "Bmatrix": "{}", "vmatrix": "||",
    "Vmatrix": "‖‖", "cases": "{", "dcases": "{", "rcases": "}", "aligned": "", "align": "", "align*": "", "split": "",
    "gathered": "", "gather": "", "gather*": "", "equation": "", "equation*": "",
  ]
  private static let sizedDelimiters: Set<String> = Set(
    ["big", "Big", "bigg", "Bigg"].flatMap { size in ["", "l", "r", "m"].map { size + $0 } })

  private mutating func command(_ name: String) throws -> String {
    if let other = Self.respelled[name] {
      // Either another command or a plain character.
      if other == " " { return "\\ " }
      if let first = other.first, other.count == 1, !",:;!".contains(first) {
        return "{\(standIn(for: first))}"
      }
      return try command(other)
    }
    if let (kind, character) = Self.missing[name] { return "\\\(kind){\(standIn(for: character))}" }

    switch name {
    case "frac", "dfrac", "tfrac", "cfrac":
      if name == "cfrac" { skipSpaces(); if next == "[" { throw Unsupported() } }
      fractionRules += 1
      return "\\\(name){\(try argument())}{\(try argument())}"
    case "binom", "dbinom", "tbinom":
      symbols += "()"
      return "\\\(name){\(try argument())}{\(try argument())}"
    case "sqrt":
      decorations += 1
      skipSpaces()
      let degree = take("[") ? "[\(try list(until: .bracket))]" : ""
      return "\\sqrt\(degree){\(try argument())}"
    case "overset", "underset", "stackrel":
      return "\\\(name){\(try argument())}{\(try argument())}"
    case "substack":
      skipSpaces()
      guard take("{") else { throw Unsupported() }
      alignments.append(nil)
      return "\\substack{\(try list(until: .rows))}"
    case "left": return try fence()
    case "middle":
      // Not stretched to its neighbors' height, but the same sign in the same place.
      let bar = try delimiter()
      guard ["|", "\\vert ", "\\mid ", "/"].contains(bar) else { throw Unsupported() }
      if bar == "/" { return "/" }
      symbols.removeLast()
      return try self.command("mid")
    case "limits", "nolimits": return "\\\(name) "
    case "not":
      skipSpaces()
      guard let character = next else { throw Unsupported() }
      let target: String
      if character == "\\" { target = readCommand() } else { target = String(character); index += 1 }
      guard let negated = MathEmbedding.negated(target) else { throw Unsupported() }
      symbols += negated
      return target.first!.isLetter ? "\\not\\\(target) " : "\\not\(target)"
    case "bra":
      symbols += "⟨|"
      return "\\langle \(try argument())\\rvert "
    case "ket":
      symbols += "|⟩"
      return "\\lvert \(try argument())\\rangle "
    case "braket":
      symbols += "⟨⟩"
      return "\\langle \(try argument())\\rangle "
    case "pmod":
      symbols += "(mod)"
      return "\\pmod{\(try argument())}"
    case "operatorname", "operatorname*":
      let word = try rawArgument().filter { $0 != " " }
      guard !word.isEmpty, word.allSatisfy({ $0.isASCII && $0.isLetter }) else { throw Unsupported() }
      symbols += word
      return "\\\(name){\(word)}"
    case "tag", "tag*":
      let label = try rawArgument()
      return "\\qquad \\text{\(text(name == "tag" ? "(\(label))" : label))}"
    case "hspace", "mspace", "hskip":
      guard try rawArgument().contains(#/^\s*[0-9.]+\s*(em|ex|pt|mm|cm|in|mu)\s*$/#) else { throw Unsupported() }
      return "\\quad "
    case "nonumber", "notag": return ""
    case "begin": return try environment()
    default: break
    }

    if Self.accents.contains(name) {
      // An empty accent has nothing to sit on.
      let before = symbols.count
      let body = try argument()
      guard symbols.count > before else { throw Unsupported() }
      decorations += 1
      // Over one letter the wide accents look like the plain ones, which every font has.
      let narrow = ["widehat": "hat", "widetilde": "tilde", "overrightarrow": "vec"][name]
      return "\\\(symbols.count == before + 1 ? narrow ?? name : name){\(body)}"
    }
    if Self.decorating.contains(name) {
      decorations += 1
      return "\\\(name){\(try argument())}"
    }
    if Self.arrows.contains(name) {
      decorations += 1
      skipSpaces()
      let below = take("[") ? "[\(try list(until: .bracket))]" : ""
      return "\\\(name)\(below){\(try argument())}"
    }
    if let (style, isStyled) = Self.letterStyles[name] {
      let before = symbols.count
      let body = try argument()
      guard symbols[before...].allSatisfy(isStyled) else { throw Unsupported() }
      return "\\\(style){\(body)}"
    }
    // The old switches style everything after them. Only the braced form is unambiguous.
    if let style = ["bf": "mathbf", "rm": "mathrm", "cal": "mathcal", "it": "mathit"][name] {
      skipSpaces()
      guard next == "{" else { throw Unsupported() }
      return try command(style)
    }
    if let style = Self.textStyles[name] { return try textArgument(style: style) }
    if Self.sizedDelimiters.contains(name) {
      let sign = try delimiter()
      return sign == "." ? "" : "\\\(name)\(sign)"
    }

    guard !Self.refused.contains(name), let drawn = MathEmbedding.symbol(for: name) else { throw Unsupported() }
    symbols += drawn.filter { $0 != " " }
    // The space keeps the name apart from what follows, even a `*`.
    return "\\\(name) "
  }

  /// `\left( ... \right)`. The cursor is after `\left`.
  private mutating func fence() throws -> String {
    let left = try delimiter()
    let body = try list(until: .right)
    let right = try delimiter()
    return "\\left\(left) \(body)\\right\(right) "
  }

  /// A delimiter's name as SwiftMath knows it.
  private mutating func delimiter() throws -> String {
    skipSpaces()
    guard let character = next else { throw Unsupported() }
    if character == "." { index += 1; return "." }
    // Its angle brackets are old code points that math fonts lack.
    let angles: [String: String] = ["<": "langle", ">": "rangle", "⟨": "langle", "⟩": "rangle", "lt": "langle", "gt": "rangle"]
    if character != "\\" {
      index += 1
      if let angle = angles[String(character)] {
        symbols.append(angle == "langle" ? "⟨" : "⟩")
        return "\\\(angle) "
      }
      guard "()[]/|".contains(character) else { throw Unsupported() }
      symbols.append(character)
      return String(character)
    }
    let command = readCommand()
    let name = angles[command] ?? command
    if name == "|" { symbols.append("‖"); return "\\|" }
    guard MathEmbedding.isDelimiter(name) || name == "{" || name == "}", name.count > 1 || "{}".contains(name)
    else { throw Unsupported() }
    // Only the count matters: a fence is placed by glyph.
    symbols.append("(")
    return "\\\(name) "
  }

  private mutating func environmentName() throws -> String {
    try rawArgument().trimmingCharacters(in: .whitespaces)
  }

  private mutating func environment() throws -> String {
    let name = try environmentName()
    skipSpaces()
    if name == "array" {
      // `{cc}` or `{ll}`. A `|` would be a rule SwiftMath can't draw.
      let columns = try rawArgument().filter { $0 != " " }
      let alignment = try columns.map { column -> MTColumnAlignment in
        switch column {
        case "l": return .left
        case "c": return .center
        case "r": return .right
        default: throw Unsupported()
        }
      }
      alignments.append(alignment)
      return "\\begin{matrix}\(try list(until: .environment(name)))\\end{matrix}"
    }
    guard let delimiters = Self.environments[name] else { throw Unsupported() }
    if next == "[" {
      // The position of `\begin{aligned}[t]` says nothing about its content.
      guard ["aligned", "gathered"].contains(name), index + 2 < input.count, "tbc".contains(input[index + 1]),
        input[index + 2] == "]"
      else { throw Unsupported() }
      index += 3
    }
    alignments.append(nil)
    symbols += delimiters
    return "\\begin{\(name)}\(try list(until: .environment(name)))\\end{\(name)}"
  }

  // MARK: Text

  /// Words inside a formula. Dollars switch back to math, as in `\text{if $x > 0$}`.
  private mutating func textArgument(style: String) throws -> String {
    skipSpaces()
    guard take("{") else { throw Unsupported() }
    var output = "\\\(style){", words = ""
    var braces = 0
    func flush(_ words: inout String, _ output: inout String) { output += words; words = "" }
    while let character = next {
      index += 1
      switch character {
      case "}" where braces == 0:
        flush(&words, &output)
        return output + "}"
      case "{": braces += 1
      case "}": braces -= 1
      case "$":
        guard let close = input[index...].firstIndex(of: "$"), braces == 0 else { throw Unsupported() }
        var inner = self
        inner.input = Array(input[index..<close])
        inner.index = 0
        let math = try inner.list(until: .end)
        adopt(inner)
        index = close + 1
        flush(&words, &output)
        output += "}{\(math)}\\\(style){"
      case "\\":
        guard let escaped = next, "%$#&_{} ,".contains(escaped) else { throw Unsupported() }
        index += 1
        words += escaped == "," ? " " : text(String(escaped))
      default: words += text(String(character))
      }
    }
    throw Unsupported()
  }

  /// Takes over what a parser for part of the input found.
  private mutating func adopt(_ inner: MathSource) {
    characters = inner.characters
    alignments = inner.alignments
    symbols = inner.symbols
    decorations = inner.decorations
    fractionRules = inner.fractionRules
  }

  /// Letters and digits as they are, everything else through a stand-in, because
  /// the parser would read punctuation as math.
  private mutating func text(_ words: String) -> String {
    var output = ""
    for character in words {
      if character.isWhitespace || character == "~" {
        output += " "
      } else if character.isASCII && (character.isLetter || character.isNumber) {
        symbols.append(character)
        output.append(character)
      } else {
        output += standIn(for: character == "'" ? "’" : character == "`" ? "‘" : character)
      }
    }
    return output
  }
}

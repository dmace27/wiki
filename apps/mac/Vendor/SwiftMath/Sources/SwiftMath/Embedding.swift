//
//  Embedding.swift
//  Added for Knowledge Compiler; not part of the original SwiftMath.
//

import AppKit
import CoreText

/// One unbreakable part of a formula. A long formula has several, which the text
/// around it may put on different lines.
public struct MathPiece {
    public let width: CGFloat
    public let ascent: CGFloat
    public let descent: CGFloat
    let display: MTMathListDisplay

    /// Draws with the baseline at the origin, y pointing up, in the context's fill and stroke colors.
    /// There must be a current `NSGraphicsContext`, because rules are drawn as bezier paths.
    public func draw(in context: CGContext) {
        context.saveGState()
        context.textMatrix = .identity
        display.draw(context)
        context.restoreGState()
    }
}

/// What a layout will actually put on the page, for comparing with the source.
public struct MathInventory {
    /// Every character set as text, in no particular order.
    public var characters: [Character] = []
    /// Large operators and delimiters, which are placed by glyph.
    public var glyphs = 0
    /// Accents, radicals, rules, braces and arrows over or under something.
    public var decorations = 0
    public var fractionRules = 0
    /// A glyph the font doesn't have, or a display this walk doesn't know.
    public var isIncomplete = false
}

public enum MathEmbedding {
    /// Lays out LaTeX, or returns nil if it can't be parsed.
    /// - Parameters:
    ///   - characters: real characters for private-use stand-ins in `latex`. The parser gives some
    ///     characters a meaning (a hyphen is a minus sign); a stand-in keeps them as they are.
    ///   - alignments: for each table in order of appearance, the columns' alignment, or nil for the default.
    ///   - breakWidth: a formula wider than this is split after its relations and operators.
    public static func layout(
        _ latex: String, font: MathFont, size: CGFloat, display: Bool,
        characters: [Character: Character] = [:], alignments: [[MTColumnAlignment]?] = [],
        breakWidth: CGFloat = .infinity
    ) -> (pieces: [MathPiece], inventory: MathInventory)? {
        MTLayoutConventions.current = .tex
        var error: NSError?
        guard let list = MTMathListBuilder.build(fromString: latex, error: &error), error == nil else { return nil }
        var tables = alignments[...]
        list.visit { atom in
            if let character = atom.nucleus.first, let real = characters[character] { atom.nucleus = String(real) }
            if let table = atom as? MTMathTable, let columns = tables.popFirst() ?? nil {
                for (index, alignment) in columns.enumerated() where index < table.numColumns {
                    table.set(alignment: alignment, forColumn: index)
                }
            }
        }

        let mathFont = font.mtfont(size: size)
        let style: MTLineStyle = display ? .display : .text
        guard let whole = MTTypesetter.createLineForMathList(list, font: mathFont, style: style) else { return nil }
        var inventory = MathInventory()
        whole.record(in: &inventory)

        var displays = [whole]
        if whole.width > breakWidth {
            let muUnit = mathFont.mathTable!.muUnit
            displays = list.finalized.breakable().compactMap { part, space in
                let display = MTTypesetter.createLineForMathList(part, font: mathFont, style: style)
                display?.width += space * muUnit
                return display
            }
        }
        displays.forEach { $0.useContextColor() }
        return (displays.map { MathPiece(width: $0.width, ascent: $0.ascent, descent: $0.descent, display: $0) }, inventory)
    }

    /// The symbol a command stands for, or nil if there is no such command.
    /// Spaces and styles have an empty symbol.
    public static func symbol(for command: String) -> String? {
        MTMathAtomFactory.atom(forLatexSymbol: command)?.nucleus
    }

    /// The symbol an unescaped character stands for in a formula, or nil if it would be dropped.
    public static func symbol(for character: Character) -> String? {
        (MTMathAtomFactory.atom(forCharacter: character)
            ?? MTMathAtomFactory.atom(forUnicodeCharacter: character, inTextMode: false))?.nucleus
    }

    public static func isDelimiter(_ name: String) -> Bool { MTMathAtomFactory.delimiters[name] != nil }

    /// The symbol for `\not` before a command or character, or nil if there is none.
    public static func negated(_ name: String) -> String? { MTMathListBuilder.notCombinations[name] }

    /// The height of a lowercase x, for matching a text font.
    public static func xHeight(of font: MathFont) -> CGFloat { CTFontGetXHeight(font.ctFont(withSize: 100)) / 100 }
}

extension MTMathList {
    /// Calls `body` for each atom, outermost first, in reading order.
    fileprivate func visit(_ body: (MTMathAtom) -> Void) {
        for atom in atoms {
            body(atom)
            for list in atom.children { list.visit(body) }
        }
    }

    /// The list cut after each relation and binary operator, where TeX also breaks inline formulas,
    /// and the space that follows each part in the whole formula, in mu.
    fileprivate func breakable() -> [(part: MTMathList, space: CGFloat)] {
        // A style in the middle of a list would have to carry over to later pieces.
        guard !atoms.dropFirst().contains(where: { $0.type == .style || $0.type == .size }) else { return [(self, 0)] }
        var lists: [(part: MTMathList, space: CGFloat)] = [(MTMathList(), 0)]
        for (index, atom) in atoms.enumerated() {
            lists[lists.count - 1].part.add(atom)
            let isLast = index == atoms.count - 1
            guard !isLast, atom.type == .relation || atom.type == .binaryOperator else { continue }
            // Two relations in a row belong together.
            if [.relation, .space, .punctuation, .close].contains(atoms[index + 1].type) { continue }
            // With nothing after it, a binary operator would become a sign and lose the space before it.
            lists[lists.count - 1].part.add(MTMathAtom(type: .ordinary, value: ""))
            lists[lists.count - 1].space = atom.type == .relation ? 5 : 4
            lists.append((MTMathList(), 0))
        }
        return lists
    }
}

extension MTMathAtom {
    fileprivate var children: [MTMathList] {
        var lists: [MTMathList?]
        switch self {
        case let fraction as MTFraction: lists = [fraction.numerator, fraction.denominator]
        case let radical as MTRadical: lists = [radical.degree, radical.radicand]
        case let inner as MTInner: lists = [inner.innerList]
        case let line as MTOverLine: lists = [line.innerList]
        case let line as MTUnderLine: lists = [line.innerList]
        case let accent as MTAccent: lists = [accent.innerList]
        case let box as MTBoxed: lists = [box.innerList]
        case let box as MTEnclose: lists = [box.innerList]
        case let table as MTMathTable: lists = table.cells.flatMap { $0 }
        default: lists = []
        }
        // A script can be typeset as an argument (\overset), so it isn't always last on the page.
        lists += [superScript, subScript]
        return lists.compactMap { $0 }
    }
}

extension MTDisplay {
    fileprivate var parts: [MTDisplay]? {
        let parts: [MTDisplay?]
        switch self {
        case is MTCTLineDisplay, is MTGlyphDisplay, is MTGlyphConstructionDisplay: parts = []
        case let list as MTMathListDisplay: parts = list.subDisplays
        case let fraction as MTFractionDisplay: parts = [fraction.numerator, fraction.denominator]
        case let radical as MTRadicalDisplay: parts = [radical.degree, radical.radicand]
        case let limits as MTLargeOpLimitsDisplay: parts = [limits.nucleus, limits.upperLimit, limits.lowerLimit]
        case let line as MTLineDisplay: parts = [line.inner]
        case let box as MTBoxDisplay: parts = [box.inner]
        case let stretched as MTStretchedGlyphDisplay: parts = [stretched.inner]
        case let accent as MTAccentDisplay: parts = [accent.accentee]
        default: return nil
        }
        return parts.compactMap { $0 }
    }

    /// Text lines carry their own color unless told to use the context's.
    fileprivate func useContextColor() {
        if let line = self as? MTCTLineDisplay, let text = line.attributedString {
            let copy = NSMutableAttributedString(attributedString: text)
            let fromContext = NSAttributedString.Key(kCTForegroundColorFromContextAttributeName as String)
            copy.addAttribute(fromContext, value: true, range: NSRange(location: 0, length: copy.length))
            line.attributedString = copy
        }
        parts?.forEach { $0.useContextColor() }
    }

    fileprivate func record(in inventory: inout MathInventory) {
        func check(_ glyphs: [CGGlyph]) { if glyphs.contains(0) || glyphs.isEmpty { inventory.isIncomplete = true } }
        switch self {
        case let line as MTCTLineDisplay:
            inventory.characters += Array(line.attributedString?.string ?? "")
            for run in CTLineGetGlyphRuns(line.line) as? [CTRun] ?? [] {
                var glyphs = [CGGlyph](repeating: 0, count: CTRunGetGlyphCount(run))
                CTRunGetGlyphs(run, CFRange(), &glyphs)
                check(glyphs)
            }
        case let glyph as MTGlyphDisplay:
            inventory.glyphs += 1
            check([glyph.glyph])
        case let construction as MTGlyphConstructionDisplay:
            inventory.glyphs += 1
            check(construction.glyphs)
        case let radical as MTRadicalDisplay:
            inventory.decorations += 1
            switch radical._radicalGlyph {
            case let glyph as MTGlyphDisplay: check([glyph.glyph])
            case let construction as MTGlyphConstructionDisplay: check(construction.glyphs)
            default: inventory.isIncomplete = true
            }
        case let accent as MTAccentDisplay:
            if let glyph = accent.accent { check([glyph.glyph]); inventory.decorations += 1 }
        case let stretched as MTStretchedGlyphDisplay:
            check([stretched.glyph])
            inventory.decorations += 1
        case is MTLineDisplay, is MTBoxDisplay:
            inventory.decorations += 1
        case let fraction as MTFractionDisplay:
            if fraction.lineThickness > 0 { inventory.fractionRules += 1 }
        default: break
        }
        guard let parts else { inventory.isIncomplete = true; return }
        parts.forEach { $0.record(in: &inventory) }
    }
}

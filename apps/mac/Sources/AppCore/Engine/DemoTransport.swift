import AppKit
import CryptoKit
import Foundation

/// An invented project held in memory. It answers every method in ENGINE.md, so
/// the whole interface can be used, tested, and photographed without a model,
/// a database, or anyone's real notes.
public final class DemoTransport: Transport, @unchecked Sendable {
  public enum Size: String, Sendable { case empty, normal, large }
  typealias JSON = [String: Any]

  private let lock = NSLock()
  private var notes: [JSON] = []
  private var pages: [String: [JSON]] = [:]
  private var concepts: [String: [JSON]] = [:]
  private var proposals: [JSON] = []
  private var articles: [JSON] = []
  private let folder: URL
  private let failingItem: Int?
  private let step: TimeInterval

  /// `step` is how long one page or article takes in a pretend job.
  /// Set failingItem to a one-based position in a transcription or writing job.
  public init(_ size: Size = .normal, step: TimeInterval = 0.4, failingItem: Int? = nil) {
    self.failingItem = failingItem
    self.step = step
    // Shared by every demo in this process: tests make many, and drawing is slow.
    folder = FileManager.default.temporaryDirectory.appendingPathComponent("kc-demo-\(getpid())")
    try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    if size != .empty { fill(large: size == .large) }
  }

  // MARK: Content

  private static let lines: [[(text: String, flag: String?, readAs: String?)]] = [
    [("Conditional probability", nil, nil),
     ("P(A|B) is the chance of A once we know B happened.", nil, nil),
     (#"$P(A|B) = \frac{P(A \cap B)}{P(B)}$, as long as $P(B) > 0$"#, nil, nil),
     ("Example: draw 2 cards without replacement.", nil, nil),
     (#"$P(\text{2nd ace} \mid \text{1st ace}) = \frac{3}{51}$"#, "The number 51 wasn't in the first reading", "P(2nd ace | 1st ace) = 3/5l"),
     ("The sample space shrinks to B, then we rescale.", nil, nil)],
    [("Law of total probability", nil, nil),
     (#"Split the sample space into $B_1, B_2, \dots, B_n$"#, nil, nil),
     (#"$P(A) = \sum_{i=1}^{n} P(A|B_i)\,P(B_i)$"#, nil, nil),
     ("The pieces must not overlap and must cover everything.", "The word overlap looks different in the first reading", "pieces must not over lop and must"),
     ("Think: weighted average of the conditional chances", nil, nil)],
    [("Bayes' rule", nil, nil),
     (#"$P(B|A) = \frac{P(A|B)\,P(B)}{P(A)}$"#, "The symbols may be swapped", "P(A|B) = P(B|A) P(B) / P(A)"),
     ("It turns the question around.", nil, nil),
     (#"Test is 99% accurate, 1 in 1000 have the disease, so $P(D|+) \approx 0.09$"#, nil, nil),
     ("Most positives are false when the disease is rare!", nil, nil)],
    [("Independence", nil, nil),
     (#"A and B are independent if $P(A \cap B) = P(A)P(B)$"#, nil, nil),
     (#"Same as $P(A|B) = P(A)$: knowing B tells us nothing"#, nil, nil),
     ("NOT the same as disjoint. Disjoint events are very dependent.", nil, nil)],
    [("Expected value", nil, nil),
     (#"$E[X] = \sum_x x\,P(X = x)$"#, nil, nil),
     (#"Linear, always: $E[X+Y] = E[X] + E[Y]$"#, nil, nil),
     (#"Fair die: $E[X] = \frac{1+2+3+4+5+6}{6} = 3.5$"#, "The number 3.5 wasn't in the first reading", "E(x) = 21/6 = 35")],
  ]

  private func fill(large: Bool) {
    addNote("nt_prob8", "Probability week 8", handwritten: true, count: large ? 60 : 14, checked: 5)
    addNote("nt_linalg", "Linear algebra midterm review", handwritten: true, count: 9, checked: 9)
    addNote("nt_stats", "Statistics chapter 4", handwritten: false, count: 22, checked: 22)
    addNote("nt_new", "Probability week 9", handwritten: true, count: 6, checked: 0, read: false)
    concepts["nt_linalg"] = [
      ["title": "Eigenvalues", "pages": [1, 2, 3], "action": "create"],
      ["title": "Diagonalization", "pages": [4, 5], "action": "create"],
      ["title": "Orthogonal projection", "pages": [6], "action": "create"],
      ["title": "Least squares", "pages": [7, 8], "action": "create"],
      ["title": "Independence", "pages": [9], "action": "update", "article_id": "art_ind"],
    ]
    addArticle("art_cond", "Conditional probability", Self.conditional)
    addArticle("art_ind", "Independence", Self.independence)
    addArticle("art_exp", "Expected value", Self.expected)
    if large { for n in 1...300 { addArticle("art_x\(n)", "Example concept \(n)", Self.expected) } }
    propose("prp_bayes", "Bayes' rule", Self.bayes, before: nil)
    propose("prp_total", "Law of total probability", Self.total, before: nil)
    propose("prp_ind", "Independence", Self.independence.replacingOccurrences(of: "\n\n## Sources", with: "\n\nIndependence of three events needs every pair, and all three together, to multiply. [^pg_nt_prob8_4]\n\n## Sources"), before: Self.independence)
    if large { proposeMany() }
  }

  /// Enough waiting articles to fill a list, with the awkward cases on top: a
  /// file in the way, one that can't be added, and a very long title.
  private func proposeMany() {
    propose("prp_way", "Random variables", Self.expected, before: nil)
    proposals[proposals.count - 1]["file_in_the_way"] = true
    propose("prp_bad", "Variance", Self.expected, before: nil)
    proposals[proposals.count - 1]["valid"] = false
    proposals[proposals.count - 1]["token"] = nil
    proposals[proposals.count - 1]["problems"] = ["One paragraph has no source page"]
    let long = "The relationship between the moment generating function of a sum of independent random variables and the product of their individual moment generating functions"
    propose("prp_long", long, Self.document(long, "## Explanation\n\nMoment generating functions multiply. [^pg_nt_prob8_5]", sources: [5]), before: nil)
    for n in 1...34 { propose("prp_x\(n)", "New concept \(n)", Self.expected, before: nil) }
  }

  private func addNote(_ id: String, _ name: String, handwritten: Bool, count: Int, checked: Int, read: Bool = true) {
    notes.append(["note_id": id, "name": name, "kind": handwritten ? "pdf" : "pdf", "handwritten": handwritten, "was_read": read, "planned": count])
    pages[id] = read ? (1...count).map { page(id, $0, handwritten: handwritten, checked: $0 <= checked) } : []
  }

  private func page(_ note: String, _ number: Int, handwritten: Bool, checked: Bool, suggested: Bool = true) -> JSON {
    let content = Self.lines[(number - 1) % Self.lines.count]
    let text = content.map(\.text).joined(separator: "\n")
    var page: JSON = ["page_id": "pg_\(note)_\(number)", "page_number": number, "image_path": ownCopy(draw(note, number, content.map(\.text), handwritten), note, number)]
    // One page in the invented notebook is blank and one couldn't be read.
    if handwritten, number == 7 { page["state"] = "blank"; page["text"] = "" }
    else if handwritten, number == 9, !checked { page["state"] = "failed"; page["text"] = "" }
    else if !handwritten { page["state"] = "ready"; page["text"] = text }
    else if checked { page["state"] = "checked"; page["text"] = text }
    else {
      page["state"] = "to_check"
      page["text"] = content.map { $0.readAs ?? $0.text.filter { !"$\\{}".contains($0) } }.joined(separator: "\n")
      if suggested { page["suggestion"] = Self.suggestion(content) }
    }
    page["text_sha256"] = Self.hash(page["text"] as! String)
    return page
  }

  private static func suggestion(_ content: [(text: String, flag: String?, readAs: String?)]) -> JSON {
    ["text": content.map(\.text).joined(separator: "\n"), "whole_page_unchecked": false,
     "flags": content.enumerated().compactMap { index, line in
       line.flag.map { ["line": index + 1, "reasons": [$0], "read_as": line.readAs.map { [$0] } ?? []] as JSON }
     }]
  }

  private static func hash(_ text: String) -> String {
    SHA256.hash(data: Data(text.utf8)).map { String(format: "%02x", $0) }.joined()
  }

  /// A file of its own for each page, as real notes have, so image memory can be
  /// measured honestly. Links cost nothing.
  private func ownCopy(_ file: String, _ note: String, _ number: Int) -> String {
    let link = folder.appendingPathComponent("\(note)-\(number).png").path
    try? FileManager.default.linkItem(atPath: file, toPath: link)
    return FileManager.default.fileExists(atPath: link) ? link : file
  }

  /// Draw a page once: ruled paper with a handwriting font, or plain type.
  private func draw(_ note: String, _ number: Int, _ lines: [String], _ handwritten: Bool) -> String {
    let variant = (number - 1) % Self.lines.count
    let file = folder.appendingPathComponent("\(handwritten ? "hand" : "type")-\(number == 7 && handwritten ? "blank" : "\(variant)").png")
    if FileManager.default.fileExists(atPath: file.path) { return file.path }
    let width = 1275, height = 1650
    guard let context = CGContext(data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: 0,
      space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else { return "" }
    context.setFillColor(NSColor(srgbRed: 1, green: 1, blue: 0.99, alpha: 1).cgColor)
    context.fill(CGRect(x: 0, y: 0, width: width, height: height))
    if handwritten {
      context.setStrokeColor(NSColor(srgbRed: 0.78, green: 0.86, blue: 0.94, alpha: 1).cgColor)
      for y in stride(from: 110, to: height - 120, by: 64) { context.stroke(CGRect(x: 0, y: y, width: width, height: 0), width: 2) }
    }
    if !(handwritten && number == 7) {
      let font = NSFont(name: handwritten ? "BradleyHandITCTT-Bold" : "Times New Roman", size: 42) ?? .systemFont(ofSize: 42)
      for (index, line) in lines.enumerated() {
        let plain = line.replacingOccurrences(of: #"\frac{"#, with: "(").replacingOccurrences(of: "}{", with: ")/(").replacingOccurrences(of: #"\cap"#, with: "∩").replacingOccurrences(of: #"\sum"#, with: "Σ").replacingOccurrences(of: #"\approx"#, with: "≈").replacingOccurrences(of: #"\mid"#, with: "|").replacingOccurrences(of: #"\text"#, with: "").replacingOccurrences(of: #"\dots"#, with: "…").replacingOccurrences(of: "\\,", with: " ").filter { !"$\\{}".contains($0) }
        let drawn = CTLineCreateWithAttributedString(NSAttributedString(string: plain, attributes: [.font: font, .foregroundColor: NSColor(srgbRed: 0.1, green: 0.16, blue: 0.35, alpha: 1)]))
        context.saveGState()
        context.translateBy(x: 90, y: CGFloat(height - 200 - index * 128))
        if handwritten { context.rotate(by: CGFloat(index % 3 - 1) * 0.006) }
        context.textPosition = .zero
        CTLineDraw(drawn, context)
        context.restoreGState()
      }
    }
    // Move it into place whole, so another demo never sees half a page.
    let draft = folder.appendingPathComponent(UUID().uuidString)
    if let image = context.makeImage(), let destination = CGImageDestinationCreateWithURL(draft as CFURL, "public.png" as CFString, 1, nil) {
      CGImageDestinationAddImage(destination, image, nil)
      CGImageDestinationFinalize(destination)
      _ = rename(draft.path, file.path)
    }
    return file.path
  }

  // MARK: Articles

  private static func document(_ title: String, _ body: String, sources: [Int]) -> String {
    """
    ---
    kc_schema: 1
    article_id: "art_demo"
    title: "\(title)"
    aliases: []
    ---

    # \(title)

    <!-- kc:managed:start id="knowledge-compiler" -->

    \(body)

    ## Sources

    \(sources.map { "[^pg_nt_prob8_\($0)]: [Probability week 8.pdf, p. \($0)](_sources/demo.pdf#page=\($0))" }.joined(separator: "\n"))

    <!-- kc:managed:end -->

    """
  }
  private static let bayes = document("Bayes' rule", #"""
    ## Explanation

    Bayes' rule turns a [[Conditional probability|conditional probability]] around: $P(B|A) = \frac{P(A|B)\,P(B)}{P(A)}$. It follows from writing $P(A \cap B)$ in two ways. [^pg_nt_prob8_3]

    When $P(A)$ is unknown, expand it with the [[Law of total probability]], $P(A) = \sum_{i=1}^{n} P(A|B_i)\,P(B_i)$. [^pg_nt_prob8_2]

    ## Example

    - A test is 99% accurate and 1 person in 1000 has the disease. [^pg_nt_prob8_3]
    - After a positive result, $P(D|+) \approx 0.09$, so most positives are **false**. [^pg_nt_prob8_3]

    ## Related concepts

    - [[Conditional probability]]: Bayes' rule is built from it. [^pg_nt_prob8_1]
    - [[Law of total probability]]: It supplies the denominator. [^pg_nt_prob8_2]
    """#, sources: [1, 2, 3])
  private static let total = document("Law of total probability", #"""
    ## Explanation

    Split the sample space into pieces $B_1, \dots, B_n$ that don't overlap and cover everything. Then $P(A) = \sum_{i=1}^{n} P(A|B_i)\,P(B_i)$, a weighted average of conditional chances. [^pg_nt_prob8_2]

    ## Related concepts

    - [[Bayes' rule]]: It uses this law for its denominator. [^pg_nt_prob8_3]
    """#, sources: [2, 3])
  private static let conditional = document("Conditional probability", #"""
    ## Explanation

    $P(A|B)$ is the chance of $A$ once $B$ is known to have happened: $P(A|B) = \frac{P(A \cap B)}{P(B)}$, as long as $P(B) > 0$. The sample space shrinks to $B$, and the chances are rescaled. [^pg_nt_prob8_1]

    ## Example

    Draw two cards without replacement. If the first is an ace, $P(\text{2nd ace} \mid \text{1st ace}) = \frac{3}{51}$. [^pg_nt_prob8_1]
    """#, sources: [1])
  private static let independence = document("Independence", #"""
    ## Explanation

    Events are independent when $P(A \cap B) = P(A)P(B)$. Knowing one tells you nothing about the other, so $P(A|B) = P(A)$. [^pg_nt_prob8_4]

    Independent is not the same as *disjoint*. [^pg_nt_prob8_4]
    """#, sources: [4])
  private static let expected = document("Expected value", #"""
    ## Explanation

    The expected value is the long-run average, $E[X] = \sum_x x\,P(X = x)$. It is always linear: $E[X+Y] = E[X] + E[Y]$. [^pg_nt_prob8_5]
    """#, sources: [5])

  private func addArticle(_ id: String, _ title: String, _ markdown: String) {
    articles.append(["article_id": id, "title": title, "path": "/demo/vault/\(title).md", "markdown": markdown, "updated_at": "2026-12-20T18:04:00Z"])
  }
  private func propose(_ id: String, _ title: String, _ markdown: String, before: String?) {
    let old = before?.components(separatedBy: "\n") ?? []
    let diff = markdown.components(separatedBy: "\n").map { (old.contains($0) ? " " : "+") + $0 }.joined(separator: "\n")
    var proposal: JSON = [
      "proposal_id": id, "title": title, "is_update": before != nil, "created_at": "2026-12-25T15:20:00Z",
      "token": Self.hash(markdown), "valid": true, "problems": [String](), "file_in_the_way": false,
      "path": "/demo/vault/\(title).md", "markdown": markdown, "diff": diff,
      "sources": (1...5).filter { markdown.contains("[^pg_nt_prob8_\($0)]") }.map { n -> JSON in
        ["page_id": "pg_nt_prob8_\(n)", "note_name": "Probability week 8", "page_number": n, "quotes": [Self.lines[n - 1][1].text]]
      },
    ]
    if let before { proposal["before"] = before; proposal["article_id"] = articles.first { $0["title"] as? String == title }?["article_id"] }
    proposals.append(proposal)
  }

  // MARK: Calls

  private struct Failure: Error { let code: String, message: String }

  public func call(_ request: Data) throws -> Data {
    let object = try JSONSerialization.jsonObject(with: request) as! JSON
    let response: JSON = lock.withLock {
      do { return ["ok": true, "result": try answer(object["method"] as! String, object["params"] as! JSON)] }
      catch let failure as Failure { return ["ok": false, "error": ["code": failure.code, "message": failure.message]] }
      catch { return ["ok": false, "error": ["code": "internal", "message": "\(error)"]] }
    }
    return try JSONSerialization.data(withJSONObject: response)
  }

  private func status() -> JSON {
    ["project_root": "/demo", "vault_path": "/demo/vault", "needs_recovery": false,
     "notes": notes.map { note -> JSON in
       let id = note["note_id"] as! String, list = pages[id]!
       func count(_ states: String...) -> Int { list.count { states.contains($0["state"] as! String) } }
       var note = note
       note["pages"] = ["total": list.count, "ready": count("ready", "checked"), "to_check": count("to_check"), "failed": count("failed"), "blank": count("blank")]
       note["without_suggestion"] = list.count { $0["state"] as! String == "to_check" && $0["suggestion"] == nil }
       note["concepts_found"] = concepts[id] != nil
       return note
     },
     "new_articles": proposals.map { $0.filter { ["proposal_id", "title", "is_update", "created_at"].contains($0.key) } },
     "articles": articles.map { $0.filter { $0.key != "markdown" } }.sorted { ($0["title"] as! String) < ($1["title"] as! String) }]
  }

  private func answer(_ method: String, _ params: JSON) throws -> JSON {
    let noteID = params["note_id"] as? String ?? "", articleID = params["article_id"] as? String ?? ""
    switch method {
    case "project.open": return ["status": status()]
    case "project.status": return status()
    case "project.health":
      return ["checks": [["name": "Poppler", "outcome": "ok", "detail": "26.11.0", "hint": ""],
                         ["name": "Ollama", "outcome": "ok", "detail": "Running", "hint": ""],
                         ["name": "Page model", "outcome": "warning", "detail": "qwen3.8:27b isn't installed", "hint": "Run: ollama pull qwen3.8:27b"]]]
    case "project.settings", "project.save_settings":
      return ["write_model": params["write_model"] ?? "gemma3:12b", "page_model": params["page_model"] ?? "qwen3.8:27b", "installed_models": ["gemma3:12b", "qwen3.8:27b"], "ollama_running": true]
    case "project.release_models": return [:]
    case "notes.import":
      let handwritten = params["handwritten"] as! Bool
      return ["files": (params["paths"] as! [String]).map { path -> JSON in
        // Demo paths stand in for the live importer's file hashes.
        if let index = notes.firstIndex(where: { $0["path"] as? String == path }) {
          let id = notes[index]["note_id"] as! String
          if handwritten { notes[index]["handwritten"] = true }
          return ["path": path, "note_id": id, "already_imported": true, "looks_handwritten": handwritten]
        }
        let id = "nt_\(UUID().uuidString.prefix(6))"
        addNote(id, URL(fileURLWithPath: path).deletingPathExtension().lastPathComponent, handwritten: handwritten, count: 6, checked: 0, read: false)
        notes[notes.count - 1]["path"] = path
        return ["path": path, "note_id": id, "already_imported": false, "looks_handwritten": handwritten]
      }]
    case "notes.pages":
      guard let list = pages[noteID], let note = notes.first(where: { $0["note_id"] as? String == noteID }) else { throw Failure(code: "not_found", message: "These notes aren't in the project anymore.") }
      return ["note_id": noteID, "version_id": "ver_\(noteID)", "name": note["name"]!, "pages": list]
    case "notes.save_page":
      let index = (params["page_number"] as! Int) - 1
      guard var page = pages[noteID]?[index], page["text_sha256"] as? String == params["expected_text_sha256"] as? String else {
        throw Failure(code: "changed", message: "This page changed since you opened it. It has been loaded again.")
      }
      page["text"] = params["text"]
      page["text_sha256"] = Self.hash(params["text"] as! String)
      page["state"] = (params["text"] as! String).allSatisfy(\.isWhitespace) ? "blank" : "checked"
      page["suggestion"] = nil
      pages[noteID]![index] = page
      return ["page": page]
    case "notes.concepts":
      return ["found": concepts[noteID] != nil, "stale": false, "version_id": "ver_\(noteID)", "concepts": concepts[noteID] ?? []]
    case "page.show":
      let id = params["page_id"] as! String
      for note in notes {
        let noteID = note["note_id"] as! String
        if let page = pages[noteID]!.first(where: { $0["page_id"] as? String == id }) {
          return ["page_id": id, "note_id": noteID, "note_name": note["name"]!, "page_number": page["page_number"]!, "image_path": page["image_path"]!, "text": page["text"]!]
        }
      }
      throw Failure(code: "not_found", message: "That page isn't in the project anymore.")
    case "articles.new": return ["articles": proposals]
    case "articles.add":
      return ["results": (params["items"] as! [JSON]).map { item -> JSON in
        let id = item["proposal_id"] as! String
        guard let index = proposals.firstIndex(where: { $0["proposal_id"] as? String == id }), proposals[index]["token"] as? String == item["token"] as? String else {
          return ["proposal_id": id, "added": false, "error": "This article changed since you read it. Read it again, then add it."]
        }
        let proposal = proposals.remove(at: index), title = proposal["title"] as! String
        let existing = proposal["article_id"] as? String
        articles.removeAll { $0["article_id"] as? String == existing }
        let newID = existing ?? "art_\(id)"
        addArticle(newID, title, proposal["markdown"] as! String)
        return ["proposal_id": id, "added": true, "article_id": newID]
      }]
    case "articles.discard":
      proposals.removeAll { $0["proposal_id"] as? String == params["proposal_id"] as? String }
      return [:]
    case "articles.read":
      guard let article = articles.first(where: { $0["article_id"] as? String == articleID }) else { throw Failure(code: "not_found", message: "This article isn't in the vault anymore.") }
      return article
    case "articles.search":
      let query = (params["query"] as! String).lowercased()
      return ["results": articles.filter { ($0["title"] as! String).lowercased().contains(query) || ($0["markdown"] as! String).lowercased().contains(query) }.prefix(20).map {
        ["article_id": $0["article_id"]!, "title": $0["title"]!, "excerpt": "…once we know that \(query) happened, the sample space shrinks…"]
      }]
    case "articles.history":
      return ["revisions": [["run_id": "run_2", "applied_at": "2026-12-20T18:04:00Z", "current": true, "restorable": false],
                            ["run_id": "run_1", "applied_at": "2026-12-12T09:30:00Z", "current": false, "restorable": true]]]
    case "articles.restore_preview":
      return ["run_id": params["run_id"]!, "before": Self.conditional, "after": Self.independence, "diff": " # Conditional probability\n-A line that goes away\n+A line that comes back", "token": "demo"]
    case "articles.restore": return [:]
    case "vault.check": return ["articles_checked": articles.count, "issues": [JSON]()]
    case "vault.reindex": return ["reindexed": articles.count, "moved": 0, "skipped": 0]
    default: throw Failure(code: "internal", message: "Unknown method \(method)")
    }
  }

  // MARK: Jobs

  public func run(_ method: String, _ request: Data) -> AsyncThrowingStream<Data, Error> {
    AsyncThrowingStream { continuation in
      let task = Task.detached { [self] in
        let params = (try! JSONSerialization.jsonObject(with: request) as! JSON)["params"] as! JSON
        let note = params["note_id"] as! String
        func emit(_ event: JSON) { continuation.yield(try! JSONSerialization.data(withJSONObject: event)) }
        func work(_ total: Int, _ body: (Int) -> Void) async throws {
          for index in 0..<total {
            emit(["event": "progress", "done": index, "total": total])
            try await Task.sleep(for: .seconds(step))
            lock.withLock { body(index) }
          }
          emit(["event": "progress", "done": total, "total": total])
        }
        do {
          switch method {
          case "notes.read":
            let info = lock.withLock { notes.first { $0["note_id"] as? String == note }! }
            let handwritten = info["handwritten"] as! Bool, count = info["planned"] as! Int
            var fresh: [JSON] = []
            try await work(count) { fresh.append(self.page(note, $0 + 1, handwritten: handwritten, checked: false, suggested: false)) }
            lock.withLock {
              pages[note] = fresh
              notes = notes.map { var n = $0; if n["note_id"] as? String == note { n["was_read"] = true }; return n }
            }
          case "notes.suggest":
            let waiting = lock.withLock { pages[note]!.indices.filter { pages[note]![$0]["state"] as! String == "to_check" && pages[note]![$0]["suggestion"] == nil } }
            try await work(waiting.count) { index in
              let page = waiting[index]
              if self.failingItem == index + 1 {
                emit(["event": "item", "page_number": page + 1, "outcome": "failed", "error": "Model request failed."])
                return
              }
              self.pages[note]![page]["suggestion"] = Self.suggestion(Self.lines[page % Self.lines.count])
              emit(["event": "item", "page_number": page + 1, "outcome": "suggested"])
            }
          case "notes.find_concepts":
            try await work(2) { _ in }
            lock.withLock { concepts[note] = [["title": "Bayes' rule", "pages": [3], "action": "waiting"], ["title": "Random variables", "pages": [1, 2, 5], "action": "create"], ["title": "Variance", "pages": [5], "action": "create"]] }
          case "notes.write":
            let titles = params["titles"] as! [String]
            try await work(titles.count) { index in
              if self.failingItem == index + 1 {
                emit(["event": "item", "title": titles[index], "outcome": "failed", "error": "Model request failed."])
                return
              }
              self.propose("prp_\(UUID().uuidString.prefix(6))", titles[index], Self.document(titles[index], "## Explanation\n\nA short example article. [^pg_nt_prob8_1]", sources: [1]), before: nil)
              self.concepts[note] = self.concepts[note]?.map { var c = $0; if c["title"] as? String == titles[index] { c["action"] = "waiting" }; return c }
              emit(["event": "item", "title": titles[index], "outcome": "proposed"])
            }
          default: break
          }
          emit(["event": "done", "result": JSON()])
          continuation.finish()
        } catch { continuation.finish(throwing: error) }
      }
      continuation.onTermination = { _ in task.cancel() }
    }
  }
}

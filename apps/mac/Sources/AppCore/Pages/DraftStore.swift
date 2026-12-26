import CryptoKit
import Foundation

/// Text the user typed on a page and hasn't saved.
struct Draft: Codable, Equatable, Sendable {
  var pageNumber: Int
  /// Hash of the saved page text the user was looking at.
  var sha: String
  /// The text they started from, which may be a better transcription.
  var start: String
  var text: String
  /// Doubtful lines, where they are after the edits.
  var flags: [Page.Flag]
}

/// Keeps one note's drafts on disk: Drafts/<project>/<note>/<page>-<hash>.json.
/// Files are written in order on a queue of their own, so typing never waits.
final class DraftStore: Sendable {
  let folder: URL
  // Separate visits to the same note must serialize compare-and-delete with writes.
  private static let queue = DispatchQueue(label: "kc.drafts", qos: .utility)

  init(root: URL, project: URL, noteID: String) {
    let key = SHA256.hash(data: Data(project.standardizedFileURL.path.utf8)).prefix(8)
      .map { String(format: "%02x", $0) }.joined()
    let note = noteID.replacingOccurrences(of: "/", with: "_")
    folder = root.appendingPathComponent(key).appendingPathComponent(note)
  }

  /// Demo drafts go to a temporary folder, away from real work.
  static func root(isDemo: Bool) -> URL {
    let base = isDemo
      ? FileManager.default.temporaryDirectory.appendingPathComponent("kc-demo-drafts-\(getpid())")
      : URL.applicationSupportDirectory.appendingPathComponent("Knowledge Compiler")
    return base.appendingPathComponent("Drafts")
  }

  func write(_ draft: Draft) {
    Self.queue.async { [self] in
      do {
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        try JSONEncoder().encode(draft).write(to: file(draft), options: .atomic)
        // Only after the new file is safely there: older ones for this page.
        remove(draft.pageNumber, except: file(draft).lastPathComponent)
      } catch { NSLog("Couldn't keep a draft: \(error.localizedDescription)") }
    }
  }

  func remove(_ page: Int) { Self.queue.async { [self] in remove(page, except: nil) } }

  /// A save from an earlier visit must never delete a newer edit.
  func removeIfUnchanged(_ sent: Draft) {
    Self.queue.async { [self] in
      let path = file(sent)
      guard let data = try? Data(contentsOf: path),
        let current = try? JSONDecoder().decode(Draft.self, from: data),
        current == sent else { return }
      try? FileManager.default.removeItem(at: path)
    }
  }

  /// Drafts by page. If a page has several, the newest wins.
  func load() -> [Int: Draft] {
    Self.queue.sync {
      let dated = files().map { file -> (URL, Date) in
        (file, (try? file.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate ?? .distantPast)
      }
      var drafts: [Int: Draft] = [:]
      for (file, _) in dated.sorted(by: { $0.1 < $1.1 }) {
        guard let data = try? Data(contentsOf: file), let draft = try? JSONDecoder().decode(Draft.self, from: data) else { continue }
        drafts[draft.pageNumber] = draft
      }
      return drafts
    }
  }

  /// Wait until everything asked for is on disk.
  func flush() { Self.queue.sync {} }

  private func file(_ draft: Draft) -> URL {
    folder.appendingPathComponent("\(draft.pageNumber)-\(draft.sha.prefix(16)).json")
  }
  private func files() -> [URL] {
    let found = try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: [.contentModificationDateKey])
    return (found ?? []).filter { $0.pathExtension == "json" }
  }
  private func remove(_ page: Int, except kept: String?) {
    for file in files() where file.lastPathComponent.hasPrefix("\(page)-") && file.lastPathComponent != kept {
      try? FileManager.default.removeItem(at: file)
    }
  }
}

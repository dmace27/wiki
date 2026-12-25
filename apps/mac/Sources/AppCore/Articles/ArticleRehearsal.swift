import Foundation

/// Puts a demo screen into a state that normally takes clicks, for screenshots:
///   --state read,select:2,citation:1,clean,undo,add,finished,one,stale,history
/// Steps run in order. Does nothing outside `--demo`.
@MainActor enum ArticleRehearsal {
  private static var steps = LaunchOptions.current.demo == nil ? [] : LaunchOptions.current.state

  private static func next() -> (name: String, number: Int)? {
    guard !steps.isEmpty else { return nil }
    let parts = steps.removeFirst().split(separator: ":").map(String.init)
    return (parts[0], parts.count > 1 ? Int(parts[1]) ?? 0 : 0)
  }

  static func run(app: AppModel, citations: CitationReader) async {
    let inbox = app.inbox
    while let step = next() {
      switch step.name {
      case "read":
        // Look at the first few articles for as long as reading takes.
        inbox.userIsHere = { true }
        inbox.readingTime = .milliseconds(20)
        for _ in 0..<max(1, step.number) {
          inbox.startLooking()
          try? await Task.sleep(for: .milliseconds(60))
          inbox.step(1)
        }
      case "select": inbox.select(inbox.waiting[min(step.number, inbox.waiting.count - 1)].id)
      case "citation":
        try? await Task.sleep(for: .milliseconds(200))
        if citations.order.indices.contains(step.number) { citations.open(citations.order[step.number]) }
      case "clean": inbox.marksChanges = false
      case "undo": inbox.undoTime = .seconds(60); inbox.discardSelected()
      case "add": await inbox.addSelected()?.value
      case "one": while inbox.waiting.count > 1 { inbox.discardSelected(); await inbox.commitDiscards()?.value }
      case "finished": while inbox.selected != nil { await inbox.addSelected()?.value }
      default: break
      }
    }
  }

  static func run(reader: ArticleReader, citations: CitationReader) async {
    while let step = next() {
      switch step.name {
      case "history": await reader.openHistory()
      case "select": await reader.history?.select(reader.history?.versions[step.number].runId ?? "")
      case "citation":
        try? await Task.sleep(for: .milliseconds(200))
        if citations.order.indices.contains(step.number) { citations.open(citations.order[step.number]) }
      default: break
      }
    }
  }
}

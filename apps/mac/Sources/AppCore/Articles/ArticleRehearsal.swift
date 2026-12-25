import Foundation

/// Puts a demo screen into a state that normally takes clicks, for screenshots:
///   --state read:3,select:2,discard,add,one,finished,citation:1,clean,history
/// Steps run in order, `citation` and `history` last. Does nothing outside `--demo`.
@MainActor enum ArticleRehearsal {
  private typealias Step = (name: String, number: Int)
  private static let steps: [Step] = LaunchOptions.current.demo == nil ? [] : LaunchOptions.current.state.map {
    let parts = $0.split(separator: ":").map(String.init)
    return (parts[0], parts.count > 1 ? Int(parts[1]) ?? 0 : 0)
  }
  /// A snapshot draws the screen in a second window. The inbox is shared, so
  /// its steps run once; each window opens its own side panel.
  private static var inboxSteps: Task<Void, Never>?

  static func run(app: AppModel, citations: CitationReader) async {
    guard !steps.isEmpty else { return }
    if inboxSteps == nil { inboxSteps = Task { for step in steps { await take(step, app.inbox) } } }
    await inboxSteps?.value
    await openCitation(citations)
  }

  private static func take(_ step: Step, _ inbox: ArticleInbox) async {
    switch step.name {
    case "read":
      // Look at the first few articles for as long as reading takes.
      inbox.userIsHere = { true }
      inbox.readingTime = .milliseconds(20)
      for _ in 0..<max(1, step.number) {
        inbox.startLooking()
        try? await Task.sleep(for: .milliseconds(80))
        inbox.step(1)
      }
    case "select":
      if inbox.waiting.indices.contains(step.number) { inbox.select(inbox.waiting[step.number].id) }
    case "clean": inbox.marksChanges = false
    case "discard": inbox.discardSelected()
    case "add": await inbox.addSelected()?.value
    case "one": while inbox.waiting.count > 1 { inbox.discardSelected(); await inbox.commitDiscards()?.value }
    case "finished": while inbox.selected != nil { await inbox.addSelected()?.value }
    default: break
    }
  }

  static func run(reader: ArticleReader, citations: CitationReader) async {
    if steps.contains(where: { $0.name == "history" }), reader.history == nil { await reader.openHistory() }
    await openCitation(citations)
  }

  private static func openCitation(_ citations: CitationReader) async {
    guard let step = steps.first(where: { $0.name == "citation" }), citations.selectedID == nil else { return }
    try? await Task.sleep(for: .milliseconds(100))
    if citations.order.indices.contains(step.number) { citations.open(citations.order[step.number]) }
  }
}

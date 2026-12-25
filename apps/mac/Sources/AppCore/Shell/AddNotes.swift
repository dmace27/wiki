import CoreGraphics
import SwiftUI
import UniformTypeIdentifiers

/// Files waiting to be added, and whether they are handwritten.
struct PendingImport: Identifiable, Equatable {
  let id = UUID()
  let files: [URL]
  var handwritten: Bool
  static let types: [UTType] = [.pdf, .plainText, UTType(filenameExtension: "md") ?? .plainText]

  static func accepts(_ file: URL) -> Bool { ["pdf", "md", "markdown", "txt"].contains(file.pathExtension.lowercased()) }
  var needsQuestion: Bool { files.contains { $0.pathExtension.lowercased() == "pdf" } }

  init(_ files: [URL]) {
    self.files = files
    handwritten = files.contains(where: Self.looksHandwritten)
  }

  /// A guess from the program that made the PDF, only to preselect the answer.
  static func looksHandwritten(_ file: URL) -> Bool {
    guard file.pathExtension.lowercased() == "pdf", let info = CGPDFDocument(file as CFURL)?.info else { return false }
    return ["Producer", "Creator"].contains { key in
      var value: CGPDFStringRef?
      guard CGPDFDictionaryGetString(info, key, &value), let value, let text = CGPDFStringCopyTextString(value) as String? else { return false }
      let program = text.lowercased()
      return ["goodnotes", "notability", "noteshelf", "nebo"].contains { program.contains($0) }
        || (program.contains("ios") && program.contains("quartz pdfcontext"))
    }
  }
}

/// The one question the app can't answer itself.
struct AddNotesSheet: View {
  @State var pending: PendingImport
  let add: (PendingImport) -> Void
  let cancel: () -> Void

  var body: some View {
    VStack(alignment: .leading, spacing: Theme.lg) {
      Text(pending.files.count == 1 ? pending.files[0].deletingPathExtension().lastPathComponent : "\(pending.files.count) files")
        .font(Theme.title).tracking(-0.5).lineLimit(2)
      HStack(spacing: Theme.sm) {
        choice("Handwritten", "scribble.variable", true, "You check each page")
        choice("Typed", "text.alignleft", false, "Used as it is")
      }
      HStack(spacing: Theme.sm) {
        Spacer()
        Button("Cancel", action: cancel).buttonStyle(.quiet).keyboardShortcut(.cancelAction)
        Button("Add notes") { add(pending) }.buttonStyle(.primary).keyboardShortcut(.defaultAction)
      }
    }
    .padding(Theme.xl).frame(width: 420)
    .background(Color.theme(Theme.surface)).foregroundStyle(Color.theme(Theme.text))
  }

  private func choice(_ title: String, _ icon: String, _ value: Bool, _ detail: String) -> some View {
    let on = pending.handwritten == value
    return Button { pending.handwritten = value } label: {
      VStack(alignment: .leading, spacing: Theme.xs) {
        Image(systemName: icon).font(.system(size: 20)).frame(height: 28)
        Text(title).font(Theme.strong)
        Text(detail).font(Theme.caption).foregroundStyle(Color.theme(Theme.muted))
      }
      .foregroundStyle(Color.theme(on ? Theme.primary : Theme.text))
      .frame(maxWidth: .infinity, alignment: .leading).padding(Theme.md)
      .overlay(RoundedRectangle(cornerRadius: Theme.controlRadius).strokeBorder(Color.theme(on ? Theme.primary : Theme.border), lineWidth: on ? 2 : 1))
      .contentShape(.rect)
    }
    .buttonStyle(.plain).accessibilityAddTraits(on ? .isSelected : [])
  }
}

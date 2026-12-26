import Foundation

// Swift mirrors of the types in ENGINE.md. Decoding converts snake_case.

public struct ProjectStatus: Codable, Equatable, Sendable {
  public var projectRoot: String
  public var vaultPath: String
  public var needsRecovery: Bool
  public var notes: [Note]
  public var newArticles: [NewArticleSummary]
  public var articles: [ArticleSummary]
}

/// One imported file.
public struct Note: Codable, Equatable, Identifiable, Sendable {
  public struct PageCounts: Codable, Equatable, Sendable {
    public var total: Int
    public var ready: Int
    public var toCheck: Int
    public var failed: Int
    public var blank: Int
  }
  public var noteId: String
  public var name: String
  public var kind: String
  public var handwritten: Bool
  public var wasRead: Bool
  public var pages: PageCounts
  public var withoutSuggestion: Int
  public var conceptsFound: Bool
  public var id: String { noteId }
  /// Pages only a person can settle.
  public var needsYou: Int { pages.toCheck + pages.failed }
}

public struct NewArticleSummary: Codable, Equatable, Identifiable, Sendable {
  public var proposalId: String
  public var title: String
  public var isUpdate: Bool
  public var createdAt: String
  public var id: String { proposalId }
}

public struct ArticleSummary: Codable, Equatable, Identifiable, Sendable {
  public var articleId: String
  public var title: String
  public var path: String
  public var updatedAt: String
  public var id: String { articleId }
}

public enum PageState: String, Codable, Sendable {
  case ready, toCheck = "to_check", checked, failed, blank
}

public struct Page: Codable, Equatable, Identifiable, Sendable {
  public struct Flag: Codable, Equatable, Sendable {
    /// One-based line of the suggestion.
    public var line: Int
    public var reasons: [String]
    public var readAs: [String]
  }
  public struct Suggestion: Codable, Equatable, Sendable {
    public var text: String
    public var wholePageUnchecked: Bool
    public var flags: [Flag]
  }
  public var pageId: String
  public var pageNumber: Int
  public var imagePath: String?
  public var text: String
  public var textSha256: String
  public var state: PageState
  public var suggestion: Suggestion?
  public var id: Int { pageNumber }
  public var needsYou: Bool { state == .toCheck || state == .failed }
}

public struct NotePages: Codable, Equatable, Sendable {
  public var noteId: String
  public var versionId: String
  public var name: String
  public var pages: [Page]
}

public struct SavedPage: Codable, Sendable { public var page: Page }

public struct Concept: Codable, Equatable, Identifiable, Sendable {
  public enum Action: String, Codable, Sendable { case create, update, waiting }
  public var title: String
  public var pages: [Int]
  public var action: Action
  public var articleId: String?
  public var id: String { title }
}

public struct ConceptList: Codable, Equatable, Sendable {
  public var found: Bool
  public var stale: Bool
  public var incomplete: Bool?
  public var versionId: String?
  public var concepts: [Concept]
}

/// A page an article cites, as it was when it was cited.
public struct SourcePage: Codable, Equatable, Identifiable, Sendable {
  public var pageId: String
  public var noteId: String
  public var noteName: String
  public var pageNumber: Int
  public var imagePath: String?
  public var text: String
  public var id: String { pageId }
}

public struct NewArticle: Codable, Equatable, Identifiable, Sendable {
  public struct Source: Codable, Equatable, Identifiable, Sendable {
    public var pageId: String
    public var noteName: String
    public var pageNumber: Int
    public var quotes: [String]
    public var id: String { pageId }
  }
  public var proposalId: String
  public var articleId: String?
  public var title: String
  public var isUpdate: Bool
  public var createdAt: String
  /// Proof of the exact version shown. Adding needs it.
  public var token: String?
  public var valid: Bool
  public var problems: [String]
  public var fileInTheWay: Bool
  public var path: String
  public var markdown: String?
  public var before: String?
  public var diff: String
  public var sources: [Source]
  public var id: String { proposalId }
}

public struct NewArticles: Codable, Sendable { public var articles: [NewArticle] }

public struct AddResults: Codable, Sendable {
  public struct Item: Codable, Sendable {
    public var proposalId: String
    public var added: Bool
    public var articleId: String?
    public var error: String?
  }
  public var results: [Item]
}

public struct Article: Codable, Equatable, Sendable {
  public var articleId: String
  public var title: String
  public var path: String
  public var markdown: String
  public var updatedAt: String
}

public struct SearchResults: Codable, Sendable {
  public struct Hit: Codable, Equatable, Identifiable, Sendable {
    public var articleId: String
    public var title: String
    public var excerpt: String
    public var id: String { articleId }
  }
  public var results: [Hit]
}

public struct ArticleHistory: Codable, Sendable {
  public struct Revision: Codable, Equatable, Identifiable, Sendable {
    public var runId: String
    public var appliedAt: String
    public var current: Bool
    public var restorable: Bool
    public var id: String { runId }
  }
  public var revisions: [Revision]
}

public struct RestorePreview: Codable, Sendable {
  public var runId: String
  public var before: String?
  public var after: String
  public var diff: String
  public var token: String
}

public struct ImportResults: Codable, Sendable {
  public struct File: Codable, Equatable, Sendable {
    public var path: String
    public var noteId: String?
    public var alreadyImported: Bool
    public var looksHandwritten: Bool
    public var error: String?
  }
  public var files: [File]
}

public struct Health: Codable, Sendable {
  public struct Check: Codable, Equatable, Identifiable, Sendable {
    public var name: String
    public var outcome: String
    public var detail: String
    public var hint: String
    public var id: String { name }
  }
  public var checks: [Check]
}

public struct EngineSettings: Codable, Equatable, Sendable {
  public var writeModel: String
  public var pageModel: String
  public var installedModels: [String]
  public var ollamaRunning: Bool
}

public struct VaultCheck: Codable, Sendable {
  public struct Issue: Codable, Equatable, Sendable {
    public var severity: String
    public var title: String
    public var message: String
    public var fix: String
  }
  public var articlesChecked: Int
  public var issues: [Issue]
}

public struct Nothing: Codable, Sendable {}

/// A failure the user can read as it is.
public struct EngineError: Error, Codable, Equatable, LocalizedError, Sendable {
  public var code: String
  public var message: String
  public init(code: String, message: String) {
    self.code = code
    self.message = message
  }
  public var errorDescription: String? { message }
}

/// One line of a long job's output.
public struct JobEvent: Codable, Sendable {
  public enum Kind: String, Codable, Sendable { case progress, item, done, error }
  public var event: Kind
  public var done: Int?
  public var total: Int?
  public var label: String?
  public var pageNumber: Int?
  public var title: String?
  public var outcome: String?
  public var error: EngineErrorOrText?

  /// Items carry a plain message; the final event carries a code as well.
  public enum EngineErrorOrText: Codable, Sendable {
    case text(String), full(EngineError)
    public init(from decoder: Decoder) throws {
      let container = try decoder.singleValueContainer()
      if let text = try? container.decode(String.self) { self = .text(text) }
      else { self = .full(try container.decode(EngineError.self)) }
    }
    public func encode(to encoder: Encoder) throws {
      var container = encoder.singleValueContainer()
      switch self {
      case .text(let text): try container.encode(text)
      case .full(let error): try container.encode(error)
      }
    }
    public var message: String {
      switch self { case .text(let text): text; case .full(let error): error.message }
    }
  }
}

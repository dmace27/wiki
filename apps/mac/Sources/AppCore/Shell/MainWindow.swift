import SwiftUI

struct MainWindow: View {
  let app: AppModel
  var body: some View {
    HStack(spacing: 0) {
      Color.theme(Theme.surface).frame(width: Theme.sidebarWidth)
      Edge(.vertical)
      Group {
        switch app.selection {
        case .note(let id): PageReviewScreen(app: app, noteID: id).id(id)
        case .newArticles: NewArticlesScreen(app: app)
        case .article(let id): ArticleScreen(app: app, articleID: id).id(id)
        case nil: EmptyNote("Drop a PDF here to start")
        }
      }
      .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
    .background(Color.theme(Theme.canvas))
    .foregroundStyle(Color.theme(Theme.text))
    .font(Theme.body)
    .tint(.theme(Theme.primary))
    .ignoresSafeArea()
  }
}

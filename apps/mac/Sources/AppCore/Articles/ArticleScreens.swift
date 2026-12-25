import SwiftUI

/// Articles waiting to be added to the vault.
struct NewArticlesScreen: View {
  let app: AppModel
  var body: some View { EmptyNote("New articles") }
}

/// One article from the vault, to read.
struct ArticleScreen: View {
  let app: AppModel
  let articleID: String
  var body: some View { EmptyNote("Article") }
}

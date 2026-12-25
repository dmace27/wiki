import SwiftUI

/// Check a note's pages: the handwriting beside its text. Fills the space
/// under the note's header.
struct PageReviewScreen: View {
  let app: AppModel
  let noteID: String
  var body: some View { EmptyNote("Pages") }
}

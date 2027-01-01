import SwiftUI

struct Card: View {
    @Environment(\.bleed) private var bleed
    @Environment(\.place) private var place
    @Environment(\.act) private var act
    @Environment(\.level) private var level
    var body: some View { Text("x") }
    var shown: String { "\(bleed.top) \(place) \(act == nil) \(level)" }
}

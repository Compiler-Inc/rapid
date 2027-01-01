import SwiftUI

// The whole module belongs to the main actor by default; the functions that a preview is made of do not.
struct Row: View {
    let title: String
    var isOn = false
    var body: some View {
        HStack {
            Text(title)
            if isOn { Image(systemName: "checkmark") }
        }
    }
}

final class Model {
    var titles = ["a", "b"]
    static let shared = Model()
}

#Preview("Row") { Row(title: "one", isOn: true) }

#Preview("Rows", traits: .sizeThatFitsLayout) {
    let model = Model.shared
    func title(_ n: Int) -> String { "row \(n)" }
    return VStack {
        ForEach(0..<model.titles.count, id: \.self) { n in Row(title: title(n) + model.titles[n]) }
    }
    .environment(\.lineSpacing, 3)
}

#Preview("State") {
    @Previewable @State var isOn = false
    Row(title: "state", isOn: isOn).onTapGesture { isOn.toggle() }
}

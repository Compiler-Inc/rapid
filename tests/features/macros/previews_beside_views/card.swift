import SwiftUI

struct Card: View {
    let title: String
    var lines = 1

    var body: some View {
        Text(title).lineLimit(lines)
    }

    var summary: String { "\(title), \(lines)" }
}

#Preview {
    Card(title: "one")
}

#Preview("Two lines") {
    let title = "two"
    Card(title: title, lines: 2)
}

#Preview("Row", traits: .sizeThatFitsLayout) {
    @Previewable @State var count = 1
    HStack {
        Card(title: "left", lines: count)
        Button("more") { count += 1 }
    }
}

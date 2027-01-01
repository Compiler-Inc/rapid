import SwiftUI

struct Dashboard: View {
    let wide: Bool

    var card: some View {
        Card(title: "inner", inset: 3) {
            Color.red.frame(width: 21, height: 10)
            if wide {
                Color.blue.frame(width: 150, height: 10)
            }
        }
    }

    var body: some View {
        SplitRow {
            card
        } trailing: {
            Color.green.frame(width: 6, height: 70)
        }
    }
}

@MainActor
func singleCard(side: CGFloat) -> Card<Color> {
    Card(title: "single \(Double(side))", inset: side) { Color.red }
}

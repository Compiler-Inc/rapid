import SwiftUI

struct Uses: View {
    var wide: Bool

    var body: some View {
        Card(spacing: 3) {
            Color.red.frame(width: 10, height: 10)
            if wide { Color.blue.frame(width: 90, height: 1) }
        }
    }
}

struct Nested: View {
    var body: some View {
        Lazy {
            Color.black.frame(width: 4, height: 4)
        } content: {
            Card { Color.red.frame(width: 5, height: 5) }
            Card { EmptyView() }
        }
    }
}

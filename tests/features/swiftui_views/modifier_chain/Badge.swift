import SwiftUI

struct Badge: View {
    let title: String

    var body: some View {
        Text(title)
            .font(.headline)
            .bold()
            .lineLimit(1)
            .padding(.vertical, 4)
            .offset(x: 3, y: -2)
    }
}

struct TilePair: View {
    let side: CGFloat

    var body: some View {
        HStack(spacing: 1) {
            Tile(side: side, dimmed: false)
            Tile(side: side * 2, dimmed: true)
        }
        .padding(.top, 9)
        .frame(minHeight: 100)
    }
}

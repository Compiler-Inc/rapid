import SwiftUI

struct Tile: View {
    let side: CGFloat
    let dimmed: Bool

    var body: some View {
        Color.orange
            .frame(width: side, height: side / 2)
            .padding(5)
            .padding(.horizontal, 12)
            .opacity(dimmed ? 0.25 : 1)
    }
}

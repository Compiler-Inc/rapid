import SwiftUI

struct Blocks: View {
    @Environment(\.gap) private var gap
    @Environment(\.density) private var density
    let width: CGFloat

    var body: some View {
        VStack(spacing: gap) {
            ForEach(0..<density.rows, id: \.self) { _ in
                Color.green.frame(width: width, height: 10)
            }
        }
    }
}

struct Page: View {
    var body: some View {
        HStack(spacing: 0) {
            Blocks(width: 20)
            Blocks(width: 7)
                .environment(\.gap, 30)
        }
    }
}

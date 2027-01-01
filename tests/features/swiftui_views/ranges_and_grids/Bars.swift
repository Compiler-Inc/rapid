import SwiftUI

struct Bars: View {
    let count: Int

    var body: some View {
        HStack(spacing: 0) {
            ForEach(0..<3) { index in
                Color.red.frame(width: CGFloat(index + 1), height: 10)
            }
            ForEach(0..<count, id: \.self) { _ in Color.blue.frame(width: 5, height: 5) }
        }
    }
}

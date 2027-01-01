import SwiftUI

struct Tiles: View {
    let columns = [GridItem(.fixed(20)), GridItem(.fixed(30), spacing: 2), GridItem(.flexible(minimum: 5))]

    var body: some View {
        LazyVGrid(columns: columns, spacing: 1) {
            ForEach(0..<4) { _ in Color.green.frame(height: 7) }
        }
        .frame(width: 100)
    }
}

func described(_ item: GridItem) -> String {
    switch item.size {
    case .fixed(let size): return "fixed \(size)"
    case .flexible(let low, let high): return "flexible \(low) \(high)"
    case .adaptive(let low, let high): return "adaptive \(low) \(high)"
    @unknown default: return "?"
    }
}

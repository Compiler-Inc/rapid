import SwiftUI

struct CutRectangle: Shape {
    var corner: Theme.Corner

    func path(in rect: CGRect) -> Path {
        switch corner {
        case .square:
            return Path(rect)
        case .cut(let amount):
            let size = min(CGFloat(amount), rect.width / 2)
            var path = Path()
            path.move(to: CGPoint(x: rect.minX + size, y: rect.minY))
            path.addLine(to: CGPoint(x: rect.maxX, y: rect.minY))
            path.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY))
            path.addLine(to: CGPoint(x: rect.minX, y: rect.maxY))
            path.addLine(to: CGPoint(x: rect.minX, y: rect.minY + size))
            path.closeSubpath()
            return path
        }
    }
}

struct ThemedStack<Content: View>: View {
    @Environment(\.theme) private var theme
    @ViewBuilder let content: () -> Content

    var body: some View {
        VStack(alignment: .leading, spacing: CGFloat(theme.spacing)) {
            content()
            ForEach(theme.bars, id: \.self) { width in
                CutRectangle(corner: theme.corner)
                    .fill(Color.teal)
                    .frame(width: CGFloat(width), height: 10)
            }
        }
    }
}

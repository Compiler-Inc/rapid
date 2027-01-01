import SwiftUI

struct Diamond: InsettableShape {
    var inset: CGFloat = 0

    func inset(by amount: CGFloat) -> Diamond { Diamond(inset: inset + amount) }

    func path(in rect: CGRect) -> Path {
        let r = rect.insetBy(dx: inset, dy: inset)
        return Path { path in
            path.move(to: CGPoint(x: r.midX, y: r.minY))
            path.addLine(to: CGPoint(x: r.maxX, y: r.midY))
            path.addLine(to: CGPoint(x: r.midX, y: r.maxY))
            path.addLine(to: CGPoint(x: r.minX, y: r.midY))
            path.closeSubpath()
        }
    }
}

struct Badge: View {
    let title: String
    let color: Color

    var body: some View {
        Text(title)
            .overlay { Capsule().strokeBorder(color, lineWidth: 1) }
            .background { Diamond().strokeBorder(color, lineWidth: 3) }
    }
}

func ring() -> StrokeBorderShapeView<Circle, Color, EmptyView> { Circle().strokeBorder(Color.red, lineWidth: 2) }

func edge() -> StrokeBorderShapeView<Diamond, Color, EmptyView> { Diamond().strokeBorder(Color.blue, lineWidth: 4) }

func capsule(_ amount: CGFloat) -> Capsule.InsetShape { Capsule().inset(by: amount) }

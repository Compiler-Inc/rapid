import SwiftUI

struct Wedge: Shape {
    var tip: CGFloat

    func path(in rect: CGRect) -> Path {
        var path = Path()
        path.move(to: CGPoint(x: rect.minX, y: rect.maxY))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * tip, y: rect.minY))
        path.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY))
        path.closeSubpath()
        return path
    }
}

struct Stairs: InsettableShape {
    var steps: Int
    var margin: CGFloat = 0

    func path(in rect: CGRect) -> Path {
        let area = rect.insetBy(dx: margin, dy: margin)
        let run = area.width / CGFloat(steps)
        let rise = area.height / CGFloat(steps * 2)
        var path = Path()
        for index in 0..<steps {
            let height = rise * CGFloat(index + 1)
            path.addRect(CGRect(x: area.minX + run * CGFloat(index), y: area.maxY - height, width: run, height: height))
        }
        return path
    }

    func inset(by amount: CGFloat) -> Stairs {
        var copy = self
        copy.margin += amount
        return copy
    }
}

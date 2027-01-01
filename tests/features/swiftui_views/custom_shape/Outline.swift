import SwiftUI

func bounds<S: Shape>(of shape: S, width: CGFloat, height: CGFloat) -> CGRect {
    let rect = CGRect(x: 10, y: -20, width: width, height: height)
    return shape.path(in: rect).boundingRect
}

struct Sign: View {
    let steps: Int

    var body: some View {
        VStack(spacing: 2) {
            Wedge(tip: 0.5)
                .fill(Color.orange)
                .frame(width: 64, height: 32)
            Stairs(steps: steps)
                .frame(width: 80, height: 16)
        }
    }
}

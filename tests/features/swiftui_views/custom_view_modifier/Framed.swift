import SwiftUI

struct Framed: ViewModifier {
    let inset: CGFloat
    var ruleHeight: CGFloat = 2

    func body(content: Content) -> some View {
        VStack(spacing: 0) {
            Color.black.frame(width: 10, height: ruleHeight)
            content.padding(inset)
            Color.black.frame(width: 10, height: ruleHeight)
        }
    }
}

extension View {
    func framed(inset: CGFloat) -> some View {
        modifier(Framed(inset: inset))
    }

    func framed(inset: CGFloat, rule: CGFloat) -> some View {
        modifier(Framed(inset: inset, ruleHeight: rule))
    }
}

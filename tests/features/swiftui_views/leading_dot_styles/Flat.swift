import SwiftUI

struct Flat: ButtonStyle {
    var inset: CGFloat = 3

    func makeBody(configuration: Configuration) -> some View {
        configuration.label.padding(inset).opacity(configuration.isPressed ? 0.5 : 1)
    }
}

extension ButtonStyle where Self == Flat {
    static var flat: Flat { Flat() }
    static func flat(inset: CGFloat) -> Flat { Flat(inset: inset) }
}

struct Buttons: View {
    var body: some View {
        VStack(spacing: 0) {
            Button { } label: { Color.red.frame(width: 10, height: 10) }.buttonStyle(.flat)
            Button { } label: { Color.red.frame(width: 10, height: 10) }.buttonStyle(.flat(inset: 10))
            Button { } label: { Color.red.frame(width: 10, height: 10) }.buttonStyle(.plain)
        }
    }
}

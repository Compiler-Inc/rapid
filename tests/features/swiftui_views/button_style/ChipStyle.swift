import SwiftUI

struct ChipStyle: ButtonStyle {
    let height: CGFloat
    var wide = false

    func shade(pressed: Bool) -> Double {
        return pressed ? 0.4 : (wide ? 0.9 : 1)
    }

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .frame(width: wide ? 120 : 45, height: height)
            .opacity(shade(pressed: configuration.isPressed))
    }
}

extension ButtonStyle where Self == ChipStyle {
    static var chip: ChipStyle { ChipStyle(height: 18) }

    static func chip(height: CGFloat) -> ChipStyle {
        ChipStyle(height: height, wide: true)
    }
}

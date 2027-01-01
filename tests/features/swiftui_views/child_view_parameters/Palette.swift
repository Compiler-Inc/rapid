import SwiftUI

struct Palette: View {
    let scale: CGFloat

    var first: Swatch {
        Swatch(id: -4, width: 10 * scale)
    }

    var second: Swatch {
        Swatch(id: 9, width: 25, height: 6 * scale, label: "wide", filled: false)
    }

    var captions: [String] {
        [first.caption, second.caption]
    }

    var body: some View {
        VStack(alignment: .trailing, spacing: 2) {
            first
            second
            Swatch(id: 1, width: 3)
        }
    }
}

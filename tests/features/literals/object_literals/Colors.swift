import AppKit
import SwiftUI

struct Paint: _ExpressibleByColorLiteral {
    let parts: [Float]
    init(_colorLiteralRed red: Float, green: Float, blue: Float, alpha: Float) { parts = [red, green, blue, alpha] }
}

struct Picture: _ExpressibleByImageLiteral {
    let name: String
    init(imageLiteralResourceName: String) { name = imageLiteralResourceName }
}

struct Place: _ExpressibleByFileReferenceLiteral {
    let name: String
    init(fileReferenceLiteralResourceName: String) { name = fileReferenceLiteralResourceName }
}

extension Color {
    static let light = Color(#colorLiteral(red: 0.5, green: 0.25, blue: 0.75, alpha: 1))
    static let slate = Color(#colorLiteral(red: 0.75, green: 0.5, blue: 0.25, alpha: 0.5))
    static let moving = {
        Color(NSColor(name: nil, dynamicProvider: { appearance in
            if appearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua {
                return NSColor(Color.black)
            }
            return NSColor(Color.slate)
        }))
    }()
}

func paint(_ red: Float) -> Paint { #colorLiteral(red: red, green: red / 2, blue: 0, alpha: 1) }

func kind<T: _ExpressibleByColorLiteral>(_ value: T) -> String { "\(T.self)" }

func parts(_ color: NSColor) -> [CGFloat] {
    [color.redComponent, color.greenComponent, color.blueComponent, color.alphaComponent]
}

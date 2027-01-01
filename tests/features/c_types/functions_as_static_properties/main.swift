import CoreGraphics
import Foundation

let color = CGColor(gray: 0.5, alpha: 1), space = CGColorSpaceCreateDeviceRGB(), path = CGPath(rect: .zero, transform: nil)
print(Kinds.name(of: color), Kinds.name(of: space), Kinds.name(of: path), Kinds.name(of: "text" as CFString))
print(isColor(color), isColor(space), reads())

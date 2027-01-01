import CoreGraphics

func parts(_ color: CGColor) -> [CGFloat] { (color.components ?? []) + [color.alpha, CGFloat(color.numberOfComponents)] }

func faded(_ color: CGColor) -> CGColor? { color.copy(alpha: 0.5) }

func box(_ path: CGPath) -> CGRect { path.boundingBox }

func round(_ rect: CGRect) -> CGPath { CGPath(roundedRect: rect, cornerWidth: 1, cornerHeight: 1, transform: nil) }

func plain(_ rect: CGRect) -> CGPath { CGPath(rect: rect, transform: nil) }

func isEmpty(_ path: CGPath) -> Bool { path.isEmpty }

func grown(_ path: CGPath) -> CGMutablePath? {
    let copy = path.mutableCopy()
    copy?.closeSubpath()
    return copy
}

func isSRGB(_ space: CGColorSpace) -> Bool {
    guard let name = space.name else { return false }
    return CFEqual(name, CGColorSpace.sRGB)
}

func same(_ a: CGColorSpace) -> Int { a.numberOfComponents }

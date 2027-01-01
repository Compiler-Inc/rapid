import CoreGraphics
import Foundation

func colors() -> String {
    let red = CGColor(red: 1, green: 0.5, blue: 0.25, alpha: 0.75)
    let gray = CGColor(gray: 0.5, alpha: 1)
    let clear = red.copy(alpha: 0)
    return "\(red.alpha) \(red.numberOfComponents) \(gray.alpha) \(clear?.alpha ?? -1)"
}

func paths() -> String {
    var turn = CGAffineTransform(translationX: 5, y: 6)
    let box = CGPath(rect: CGRect(x: 1, y: 2, width: 30, height: 40), transform: &turn)
    let round = CGPath(roundedRect: CGRect(x: 0, y: 0, width: 30, height: 40), cornerWidth: 3, cornerHeight: 4, transform: nil)
    let path = CGMutablePath()
    path.move(to: CGPoint(x: 1, y: 1))
    path.addLine(to: CGPoint(x: 9, y: 9))
    path.closeSubpath()
    return "\(box.boundingBox) \(round.boundingBoxOfPath) \(round.isEmpty) \(path.currentPoint) \(box.contains(CGPoint(x: 10, y: 10)))"
}

func picture() -> String {
    guard let ctx = CGContext(data: nil, width: 4, height: 3, bitsPerComponent: 8, bytesPerRow: 0,
                              space: CGColorSpaceCreateDeviceRGB(),
                              bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue) else { return "no context" }
    ctx.setFillColor(CGColor(red: 1, green: 0, blue: 0, alpha: 1))
    ctx.fill(CGRect(x: 0, y: 0, width: 4, height: 3))
    ctx.saveGState()
    ctx.translateBy(x: 1, y: 1)
    ctx.setLineWidth(2)
    ctx.restoreGState()
    guard let image = ctx.makeImage() else { return "no image" }
    let part = image.cropping(to: CGRect(x: 0, y: 0, width: 2, height: 2))
    return "\(ctx.width) \(ctx.height) \(image.width) \(part?.width ?? 0)"
}

func rects() -> String {
    let r = CGRect(x: 1.5, y: 2.5, width: 10, height: 20)
    return "\(r.insetBy(dx: 1, dy: 2)) \(r.integral) \(r.union(CGRect(x: 0, y: 0, width: 1, height: 1))) \(r.midX) \(CGPoint(x: 1, y: 2).applying(CGAffineTransform(scaleX: 2, y: 3)))"
}

import CoreGraphics
import Foundation

func canvas() -> CGContext {
    CGContext(data: nil, width: 8, height: 8, bitsPerComponent: 8, bytesPerRow: 32, space: CGColorSpaceCreateDeviceRGB(),
              bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
}
/* Two C functions that the header names as one property. */
func quality(_ c: CGContext) -> [Int32] {
    let before = c.interpolationQuality.rawValue
    c.interpolationQuality = .high
    let after = c.interpolationQuality.rawValue
    c.interpolationQuality = before == 0 ? .none : .low
    return [before, after, c.interpolationQuality.rawValue]
}
func matrices(_ c: CGContext) -> [CGFloat] {
    c.textMatrix = CGAffineTransform(scaleX: 2, y: 3)
    c.textMatrix.tx += 5
    c.textPosition = CGPoint(x: 1, y: c.textMatrix.tx)
    return [c.textMatrix.a, c.textMatrix.d, c.textMatrix.tx, c.textPosition.y]
}

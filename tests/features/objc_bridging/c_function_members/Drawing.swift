import CoreGraphics

func makeContext(_ width: Int, _ height: Int) -> CGContext? {
    CGContext(data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: 0,
              space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue))
}

func paint(_ context: CGContext, _ color: CGColor) {
    context.saveGState()
    context.setFillColor(color)
    context.setLineWidth(2)
    context.fill([CGRect(x: 1, y: 1, width: 4, height: 2)])
    context.translateBy(x: 3, y: 4)
    context.restoreGState()
}

func sizes(_ image: CGImage) -> [Int] {
    [image.width, image.height, image.bitsPerPixel, image.bytesPerRow]
}

func cut(_ image: CGImage, to rect: CGRect) -> CGImage? { image.cropping(to: rect) }

func firstByte(_ context: CGContext) -> UInt8 {
    guard let data = context.data else { return 0 }
    let row = context.bytesPerRow
    return data.assumingMemoryBound(to: UInt8.self)[row * (context.height - 2) + 4]
}

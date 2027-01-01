import Foundation
import CoreVideo

func run() {
    var maybeBuffer: CVPixelBuffer?
    let status = CVPixelBufferCreate(
        kCFAllocatorDefault,
        8,
        4,
        kCVPixelFormatType_32BGRA,
        nil,
        &maybeBuffer
    )
    guard status == kCVReturnSuccess, let buf = maybeBuffer else {
        print("fail")
        return
    }
    let holder = PixelHolder(pixelBuffer: buf)
    let scaled = PixelHolder(pixelBuffer: buf, scale: 3)
    let packet = FramePacket(source: holder)
    print(holder.width, holder.scale, holder.pixelWidth())
    print(scaled.width, scaled.scale, scaled.pixelWidth())
    print(packet.source.width, holder.matchesBuffer(buf), holder.matchesBuffer(holder.pixelBuffer))
    let back: CVPixelBuffer = holder.pixelBuffer
    print(CVPixelBufferGetWidth(back), CVPixelBufferGetHeight(back))
}

import Foundation
@inline(never) func write(_ buffer: UnsafeMutableRawPointer, count: Int) {
    _ = memset(buffer, 7, count)
}
@inline(never) func make(_ count: Int) -> [UInt8] {
    var bytes = [UInt8](repeating: 0, count: count)
    bytes.withUnsafeMutableBufferPointer { buffer in
        write(buffer.baseAddress!, count: count - 1)
    }
    return bytes
}
print(make(4))

import Foundation

protocol Buffer {
    mutating func withUnsafeMutableBytes<R>(_ body: (UnsafeMutableRawBufferPointer) throws -> R) rethrows -> R
}
extension Data: Buffer {}
func bytes<T: Buffer>(_ value: inout T) -> Int {
    value.withUnsafeMutableBytes { $0.count }
}

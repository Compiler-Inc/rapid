// A function of C takes a raw pointer where it wants bytes, and integers of the other sign.
import Foundation

func text(_ bytes: [UInt8]) -> String {
    bytes.withUnsafeBytes { b in
        CFStringCreateWithBytes(kCFAllocatorDefault, b.baseAddress, b.count, CFStringBuiltInEncodings.UTF8.rawValue, false)! as String
    }
}

func lengths(_ signed: [Int8], _ unsigned: [UInt8]) -> [Int] {
    [strlen(signed), strlen(unsigned), signed.withUnsafeBufferPointer { strlen($0.baseAddress!) },
     unsigned.withUnsafeBufferPointer { strlen($0.baseAddress!) }, unsigned.withUnsafeBytes { strlen($0.baseAddress!) }]
}

func written() -> [UInt8] {
    var out = [UInt8](repeating: 7, count: 6)
    strlcpy(&out, "abc", 6)
    out.withUnsafeMutableBytes { _ = strlcat($0.baseAddress!, "d", 6) }
    return out
}

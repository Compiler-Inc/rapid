import CryptoKit

struct FourWordDigest: Digest {
    let bytes: (UInt64, UInt64, UInt64, UInt64)
    static var byteCount: Int { 32 }

    func withUnsafeBytes<R>(_ body: (UnsafeRawBufferPointer) throws -> R) rethrows -> R {
        try Swift.withUnsafeBytes(of: bytes) { try body($0) }
    }

    var description: String { "digest" }

    func hash(into hasher: inout Hasher) {
        self.withUnsafeBytes { hasher.combine(bytes: $0) }
    }
}

let a = FourWordDigest(bytes: (1, 2, 3, 4))
let b = FourWordDigest(bytes: (1, 2, 3, 4))
let c = FourWordDigest(bytes: (1, 2, 3, 5))
print(a == b, a == c)

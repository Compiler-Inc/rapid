import CryptoKit
import Foundation

struct ByteCode: MessageAuthenticationCode {
    let underlyingData: Data
    var byteCount: Int { underlyingData.count }

    func withUnsafeBytes<R>(_ body: (UnsafeRawBufferPointer) throws -> R) rethrows -> R {
        try underlyingData.withUnsafeBytes(body)
    }
}

let x = ByteCode(underlyingData: Data([1, 2, 3]))
let y = ByteCode(underlyingData: Data([1, 2, 3]))
let z = ByteCode(underlyingData: Data([4, 5, 6]))
print(x == y, x == z, x.hashValue == y.hashValue)

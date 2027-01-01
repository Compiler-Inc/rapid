import CryptoKit
import Foundation

func digestMatches(_ input: ArraySlice<UInt8>, _ expected: ArraySlice<UInt8>) -> Bool {
    let h = Insecure.SHA1.hash(data: input)
    return h == expected
}

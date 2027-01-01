import CryptoKit
import Foundation

print(checkIntEq(0), digestMatches(SHA256.self, Data([1, 2, 3])))

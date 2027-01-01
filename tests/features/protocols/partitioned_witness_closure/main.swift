import Foundation

var d = Data([2, 3])
print(d.withUnsafeMutableBytes { (p: UnsafeMutableRawBufferPointer) in p.count }, bytes(&d))

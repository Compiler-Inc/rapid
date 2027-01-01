import CoreGraphics
import FileProvider
import Foundation

let ptr1 = OpaquePointer(bitPattern: 0x1020)!
let ptr2 = OpaquePointer(bitPattern: 0x3040)!

let b1 = makeBundle(ptr1, ptr2, [1, 2, 3])
let b2 = makeBundle(ptr2, nil, [])

print(describeBundle(b1))
print(describeBundle(b2))
print(newtypeLayouts())

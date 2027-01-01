var flag = Bool.AtomicRepresentation(true)
var byte = Int8.AtomicRepresentation(-5)
print(flag.unwrap(), withUnsafeMutablePointer(to: &flag) { readCell($0) })
print(byte.unwrap(), withUnsafeMutablePointer(to: &byte) { readCell($0) })

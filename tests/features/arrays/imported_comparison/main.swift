import Darwin

@inline(never)
func equal(_ a: [UInt8], _ b: [UInt8]) -> Bool { a == b }
let a: [UInt8] = [1, 2, 3]
let b: [UInt8] = [1, 2, 4]
print(memcmp(a, b, 3) < 0, equal(a, b), equal(a, [1, 2, 3]))

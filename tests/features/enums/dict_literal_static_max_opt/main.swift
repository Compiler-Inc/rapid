import Foundation

let v: TaggedValue = .map([
    .str("i"): .int(-9876543210),
    .str("u"): .uint(UInt64.max),
    .str("f"): .float(3.25),
    .str("d"): .double(2.718281828459045),
    .str("b"): .bool(true),
    .str("n"): .empty,
    .str("a"): .arr([.int(1), .str("two"), .bin(Data([0, 127, 128, 255]))]),
])
print(v == v)

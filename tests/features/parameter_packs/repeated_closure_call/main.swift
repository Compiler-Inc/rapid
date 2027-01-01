func increment<each T: BinaryInteger>(_ values: repeat each T) -> (repeat each T) {
    (repeat { value in value + 1 }(each values))
}
let result = increment(4, Int8(6))
print(result.0, result.1)

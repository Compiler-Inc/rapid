let values: [UInt8] = [2, 4, 6, 8]
let n: Int16 = values.distance(from: 0, to: 3)
print(n, values.measure(2))
print(Int(values.distance(from: values.startIndex, to: values.endIndex)))

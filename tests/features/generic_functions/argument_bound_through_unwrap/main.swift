func convert<T: BinaryInteger>(_ index: T) -> Int { Int(index) }
let data = [3, 8, 13]
print(convert(data.reversed().firstIndex(of: 3)!))

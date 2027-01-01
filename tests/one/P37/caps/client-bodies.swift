func order(_ values: [Int]) -> [Int] { return values.map { $0 + 1 }.filter { $0 > 2 } }

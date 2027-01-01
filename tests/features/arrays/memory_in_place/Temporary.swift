func sumOfFirst(_ count: Int) -> Int {
    withUnsafeTemporaryAllocation(of: Int.self, capacity: count) { buffer in
        for i in 0..<count { buffer[i] = i }
        return buffer.reduce(0, +)
    }
}

func rawBytes(_ count: Int) -> Int {
    withUnsafeTemporaryAllocation(byteCount: count, alignment: 8) { buffer in
        buffer.initializeMemory(as: UInt8.self, repeating: 2)
        return buffer.count + Int(buffer[0])
    }
}

func large(_ prices: [String: Int]) -> [String] {
    prices.filter { $0.value > 1 }.map { $0.key }.sorted()
}

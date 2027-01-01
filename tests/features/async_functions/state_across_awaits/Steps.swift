final class Trail {
    private(set) var marks: [String] = []

    func mark(_ text: String) {
        marks.append(text)
    }
}

func pause(_ times: Int) async -> Int {
    for _ in 0..<times {
        await Task.yield()
    }
    return times * 100
}

func half(_ value: Double) async -> Double {
    await Task.yield()
    return value / 2
}

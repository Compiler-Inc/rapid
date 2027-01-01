final class Recorder {
    private(set) var calls: [Int] = []

    func double(_ value: Int) -> Int {
        calls.append(value)
        return value * 2
    }

    func reset() -> [Int] {
        defer { calls = [] }
        return calls
    }
}

func firstBig(_ values: [Int], _ recorder: Recorder) -> Int? {
    return values.lazy.map { recorder.double($0) }.first { $0 > 20 }
}

func eagerBig(_ values: [Int], _ recorder: Recorder) -> Int? {
    return values.map { recorder.double($0) }.first { $0 > 20 }
}

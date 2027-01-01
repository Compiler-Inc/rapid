struct Countdown: AsyncSequence {
    typealias Element = Int
    let start: Int
    let step: Int

    struct AsyncIterator: AsyncIteratorProtocol {
        var current: Int
        let step: Int

        mutating func next() async -> Int? {
            guard current >= 0 else { return nil }
            await Task.yield()
            defer { current -= step }
            return current
        }
    }

    func makeAsyncIterator() -> AsyncIterator {
        return AsyncIterator(current: start, step: step)
    }
}

struct FaultyLines: AsyncSequence {
    typealias Element = String
    let lines: [String]

    struct Fault: Error {
        let line: Int8
    }

    struct AsyncIterator: AsyncIteratorProtocol {
        let lines: [String]
        var index = 0

        mutating func next() async throws -> String? {
            if index == lines.count { return nil }
            let line = lines[index]
            index += 1
            if line.isEmpty { throw Fault(line: Int8(index)) }
            return line
        }
    }

    func makeAsyncIterator() -> AsyncIterator {
        return AsyncIterator(lines: lines)
    }
}

func numbers(from start: Int, by step: Int) async -> [Int] {
    var result: [Int] = []
    for await number in Countdown(start: start, step: step) {
        result.append(number)
    }
    return result
}

func read(_ lines: [String]) async -> String {
    var text = "|"
    do {
        for try await line in FaultyLines(lines: lines) {
            text += line + "|"
        }
    } catch let fault as FaultyLines.Fault {
        return text + " fault at \(fault.line)"
    } catch {
        return "unexpected"
    }
    return text
}

func byHand() async -> Int {
    var iterator = Countdown(start: 50, step: 20).makeAsyncIterator()
    let first = await iterator.next() ?? 0
    let second = await iterator.next() ?? 0
    return first * 1000 + second
}

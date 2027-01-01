func runTwice(_ counter: inout Counter) {
    counter.advance()
    counter.advance()
}

func bounce(from start: Int, step: Int8) -> [Int] {
    var counter = Counter(value: start, step: step)
    var seen: [Int] = []
    seen.append(counter.advance(times: 3))
    counter.reverse()
    seen.append(counter.advance(times: 5))
    seen.append(counter.changes)
    return seen
}

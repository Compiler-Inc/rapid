var events: [Int] = []
final class Record {
    let stride: Int
    init(_ stride: Int) { self.stride = stride }
    deinit { events.append(-1) }
    func step(_ n: inout Int) -> Int? {
        events.append(n)
        guard n < 6 else { return nil }
        let result = n
        n += stride
        return result
    }
}

@inline(never)
func values(_ stride: Int) -> UnfoldSequence<Int, Int> {
    let record = Record(stride)
    return sequence(state: 0) { record.step(&$0) }
}

@inline(never)
func sum<S: Sequence>(_ s: S) -> Int where S.Element == Int {
    var total = 0
    for element in s { total += element }
    return total
}

@inline(never)
func twice(_ s: UnfoldSequence<Int, Int>) -> Int {
    sum(s) + sum(s)
}

precondition(twice(values(2)) == 12)
precondition(events == [0, 2, 4, 6, 0, 2, 4, 6, -1])
events.removeAll()
precondition(sum(values(4)) == 4)
precondition(events == [0, 4, 8, -1])
print(events)

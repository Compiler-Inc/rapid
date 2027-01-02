@inline(never)
func slices(_ lo: Int, _ hi: Int, _ n: Int) -> [Int] {
    let a = AnySequence(lo..<hi)
    let b = AnySequence((lo..<hi).makeIterator()).lazy
    var out = [Int]()
    for i in a.prefix(n) { out.append(i) }
    precondition(out.count == min(n, hi - lo))
    for i in b.dropFirst(n) { out.append(i) }
    precondition(out.count == hi - lo)
    for i in a.dropLast(n) { out.append(i) }
    precondition(out.count == (hi - lo) * 2 - min(n, hi - lo))
    for i in b.suffix(n) { out.append(i) }
    return out
}

@inline(never)
func partial(_ lo: Int, _ hi: Int, _ n: Int) -> [Int] {
    let a = AnySequence(lo..<hi).lazy
    let b = AnySequence((lo..<hi).makeIterator())
    var out = [Int]()
    for i in a.prefix(n) {
        if i == lo { continue }
        out.append(i)
        if out.count == 2 { break }
    }
    for i in b.dropFirst(n) {
        out.append(i)
        if out.count >= 3 { break }
    }
    return out
}

@inline(never)
func advanced(_ n: Int) -> [Int] {
    var iterator = (4..<12).makeIterator()
    _ = iterator.next()
    let source = AnySequence(iterator)
    var out = [Int]()
    for i in source.prefix(n) { out.append(i) }
    for i in source.suffix(n) { out.append(i) }
    return out
}

for length in 0...9 {
    for lo in [Int.min, -5, Int.max - length] {
        let hi = lo + length
        let twice = Array(lo..<hi) + Array(lo..<hi)
        for n in [0, 1, 7, length, length + 1, Int.max] {
            precondition(slices(lo, hi, n) == twice)
        }
    }
}
precondition(partial(Int.min, Int.max, 4) == [Int.min + 1, Int.min + 2, Int.min + 4])
precondition(partial(-6, 3, 0) == [-6, -5, -4])
precondition(advanced(2) == [5, 6, 10, 11])
var starts = 0
let custom = AnySequence { () -> IndexingIterator<Range<Int>> in
    starts += 1
    return (starts..<5).makeIterator()
}
var observed = [Int]()
for i in custom.dropFirst(1) { observed.append(i) }
for i in custom.prefix(2) { observed.append(i) }
precondition(starts == 2 && observed == [2, 3, 4, 2, 3])
print(slices(-2, 3, 3), advanced(2))

@inline(never)
func snapshot<S: Sequence>(_ input: S) -> Int where S.Element == Int {
    input.reduce(0, &+)
}

@inline(never)
func changing(_ source: inout ContiguousArray<Int>) -> Int {
    var sum = 0
    for element in source {
        sum = sum &+ element
        if source.count > 1 { source.removeLast() }
    }
    return sum
}

@inline(never)
func inPlace(_ source: inout ContiguousArray<Int>) -> Int {
    var i = 0
    var sum = 0
    while i != source.count {
        sum = sum &+ source[i]
        i += 1
        if i < source.count { source.removeLast() }
    }
    return sum
}

for n in 0...67 {
    var a = ContiguousArray(0..<n)
    let original = a
    let all = n * (n - 1) / 2
    precondition(snapshot(a) == all)
    precondition(changing(&a) == all && a.count == min(n, 1))
    var b = original
    let half = (n + 1) / 2
    precondition(inPlace(&b) == half * (half - 1) / 2)
    precondition(original.count == n && b.count == half)
}
print(snapshot(ContiguousArray([Int.max, 1, -2, 14])))

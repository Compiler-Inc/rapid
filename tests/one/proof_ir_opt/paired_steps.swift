@inline(never)
func equalTail(_ a: Int, _ b: Int, _ end: Int, _ includeFirst: Bool) -> (Bool, Int) {
    var l = a
    var r = b
    var first = includeFirst
    while true {
        let x: Int
        if first { x = l }
        else if l < end { x = l &+ 1 }
        else { return (r >= end, l) }
        let y: Int
        if first { y = r }
        else if r < end { y = r &+ 1 }
        else { return (false, r) }
        if x != y { return (false, x) }
        l = x
        r = y
        first = false
    }
}

@inline(never)
func differentBounds(_ a: Int, _ b: Int) -> Bool {
    var x = -5
    var y = -5
    var first = true
    while true {
        let l: Int
        if first { l = x }
        else if x < a { l = x &+ 1 }
        else { return y >= b }
        let r: Int
        if first { r = y }
        else if y < b { r = y &+ 1 }
        else { return false }
        if l != r { return false }
        x = l
        y = r
        first = false
    }
}

for anchor in [Int.min, -3, Int.max - 6] {
    for i in 0...6 {
        for j in 0...6 {
            for k in 0...6 {
                let a = anchor + i, b = anchor + j, n = anchor + k
                let included = equalTail(a, b, n, true)
                let skipped = equalTail(a, b, n, false)
                if a == b {
                    precondition(included == (true, max(a, n)) && included == skipped)
                } else {
                    precondition(included == (false, a))
                    if a >= n { precondition(skipped == (b >= n, a)) }
                    else if b >= n { precondition(skipped == (false, b)) }
                    else { precondition(skipped == (false, a + 1)) }
                }
            }
        }
    }
}
precondition(!differentBounds(2, 4) && !differentBounds(7, 5) && differentBounds(8, 8))
print(equalTail(-9, -9, 18, false))

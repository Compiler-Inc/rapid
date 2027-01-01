struct Counter {
    var val: Int
    mutating func bump(_ d: Int) -> Int {
        let old = val
        val += d
        return old
    }
}

@inline(never)
func makeBig(_ x: Int) -> (Int, Int, Int, Int, Int, Int) {
    return (x, x + 1, x * 2, x - 3, x ^ 0x55, x &* 13)
}

@inline(never)
func swapTwo(_ a: inout Int, _ b: inout Int) {
    (a, b) = (b, a)
}

var x = 10
var y = 25
swapTwo(&x, &y)
let (t0, t1, t2, t3, t4, t5) = makeBig(x)
var c = Counter(val: 5)
let o1 = c.bump(3)
let o2 = c.bump(7)
var (p, (q, r)) = (1, (2, 3))
(p, q, r) = (r, p, q)
print("t:\(x),\(y)|\(t0),\(t1),\(t2),\(t3),\(t4),\(t5)|\(o1),\(o2),\(c.val)|\(p),\(q),\(r)")

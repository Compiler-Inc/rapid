var seq: [Int] = []

@inline(never)
func probe(_ id: Int, _ val: Bool) -> Bool {
    seq.append(id)
    return val
}

@inline(never)
func num(_ id: Int, _ val: Int) -> Int {
    seq.append(id)
    return val
}

let a = probe(1, false) && probe(2, true)
let b = probe(3, true) && probe(4, false)
let c = probe(5, true) || probe(6, false)
let d = probe(7, false) || probe(8, true)
let e = probe(9, true) ? num(10, 11) : num(11, 22)
let f = probe(12, false) ? num(13, 33) : num(14, 44)
let g = num(15, 1) + num(16, 2) * num(17, 3)

print("vals:\(a),\(b),\(c),\(d),\(e),\(f),\(g)")
print("seq:\(seq)")

@inline(never)
func mutateArr(_ a: inout [Int]) {
    a[0] = 999
    a.append(77)
}

@inline(never)
func mutateConditional(_ a: inout [Int], _ flag: Bool) {
    if flag {
        a[1] = 888
    }
}

func run() {
    var a = [1, 2, 3, 4]
    let b = a
    let c = b
    mutateArr(&a)
    print("a=\(a) b=\(b) c=\(c)")

    var d = b
    mutateConditional(&d, false)
    print("d_no=\(d) b=\(b)")
    mutateConditional(&d, true)
    print("d_yes=\(d) b=\(b)")

    var e: [Int] = []
    e.reserveCapacity(8)
    print("e_empty=\(e.isEmpty),\(e.count),\(e.popLast() ?? -1)")
    for i in 0..<10 { e.append(i * 2) }
    let f = e
    e.insert(99, at: 3)
    let rem = e.remove(at: 0)
    let last = e.removeLast()
    print("e=\(e) f=\(f) rem=\(rem) last=\(last)")
}

run()

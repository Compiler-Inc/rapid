func makePair(_ start: Int) -> (() -> Int, (Int) -> Int) {
    var count = start
    let inc: () -> Int = {
        count += 1
        return count
    }
    let add: (Int) -> Int = { d in
        count += d
        return count
    }
    return (inc, add)
}

func makeNested(_ base: Int) -> (Int) -> (Int) -> Int {
    return { a in
        var local = base + a
        return { b in
            local += b
            return local
        }
    }
}

func run() {
    let (inc, add) = makePair(10)
    print("pair:\(inc()),\(add(5)),\(inc())")

    let f = makeNested(100)(20)
    print("nest:\(f(1)),\(f(2)),\(f(3))")

    // Recursive closure
    var fact: ((Int) -> Int)!
    fact = { n in
        if n <= 1 { return 1 }
        return n * fact(n - 1)
    }
    print("fact:\(fact(6)),\(fact(7))")
    fact = nil

    // Value-type capture snapshot vs mutable box
    var v = 42
    let captureNow = { [v] in v }
    let captureRef = { v }
    v = 99
    print("cap:\(captureNow()),\(captureRef())")
}

run()

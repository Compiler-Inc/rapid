func run() {
    var a = Gauge()
    print(a.level, a.last, taken())
    a.level = 4
    print(a.level, taken())
    let b = Gauge(level: 2)
    print(b.level, b.first, taken())
    let c = Gauge(first: 9, last: "q")
    print(c.first, c.level, c.last, taken())

    var p = Pair(low: 1, high: 8)
    print(p.low, p.high, p.all)
    p.high = 5
    print(p.all)

    var w = Wrapped(label: "text", value: "x")
    w.value = "y"
    print(w.label, w.value, w.count)
    print(Wrapped(label: "number", value: 2.5).value)

    print(Written().level, taken())
    print(Written(twice: 6).level, taken())
    print(Written(other: 8).level, taken())

    print(Counter(name: "plain").count, taken())
    print(Counter(name: "given", count: 20).count, taken())
}

func repeats() {
    do { print("one"); let r = Repeated(v: 5); print(r.x.n) }
    do { print("two"); let r = Repeated(w: 5, c: true); print(r.x.n) }
    do { print("three"); let r = Repeated(w: 5, c: false); print(r.x.n) }
    do { print("four"); let r = Branched(c: true); print(r.x.n) }
    do { print("five"); let r = Branched(c: false); print(r.x.n) }
    do { print("six"); let r = Branched(d: true); print(r.x.n) }
    do { print("seven"); let r = Branched(d: false); print(r.x.n) }
    do { print("eight"); let r = Shared(v: 5); print(r.x.n) }
}

run()
repeats()

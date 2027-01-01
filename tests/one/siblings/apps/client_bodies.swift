struct Mine: Named { var title: String { "t" }; func part() -> Int { 1 } }
func run() {
    let f = Free.make()
    print(f.more(), f.more(4), f.double, Free(twice: 6).n, halved(9))
    print(summed(["a", "bcd"]) { $0.count }, Mine().said(3))
    let g: (Int) -> Int = Free().more
    print(g(7), [1, 2].map(halved))
}

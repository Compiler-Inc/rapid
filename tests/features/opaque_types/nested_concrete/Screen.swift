struct Screen {
    let seed: Int

    var body: some Widget {
        let a = SubA(n: seed).body
        let b = SubB(n: seed + 1).body
        let c = SubC(inner: a).body
        let d = SubC(inner: b).body
        let row1 = Trio(
            a: Box(content: c, pad: 1),
            b: Box(content: d, pad: 2),
            c: Pair(first: a, second: b)
        )
        let row2 = Trio(
            a: Box(content: d, pad: 3),
            b: Pair(first: c, second: d),
            c: Box(content: c, pad: 4)
        )
        let row3 = Trio(
            a: Pair(first: row1, second: row2),
            b: Box(content: Pair(first: b, second: c), pad: 5),
            c: Trio(a: a, b: b, c: c)
        )
        let row4 = Box(
            content: Pair(
                first: Box(content: row3, pad: 6),
                second: Box(content: row1, pad: 7)
            ),
            pad: 8
        )
        return Pair(
            first: row4,
            second: Trio(
                a: Box(content: row2, pad: 9),
                b: Pair(first: row3, second: row4),
                c: Box(content: row1, pad: 10)
            )
        )
    }
}

func screenSummary(_ seed: Int) -> String {
    render(Screen(seed: seed).body)
}

func genericScreen<W: Widget>(_ seed: Int, _ w: W) -> String {
    let a = SubC(inner: w).body
    let b = SubC(inner: Pair(first: a, second: SubA(n: seed).body)).body
    let c = Pair(first: b, second: a)
    let d = Trio(a: c, b: Box(content: b, pad: 1), c: Pair(first: a, second: c))
    let e = Pair(first: d, second: Box(content: d, pad: 2))
    let f = Trio(a: e, b: Pair(first: d, second: c), c: Box(content: e, pad: 3))
    let g = Pair(first: f, second: f)
    return render(g)
}

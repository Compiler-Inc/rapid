let start = Dial(position: -44, locked: false, turns: 0)
for n in 0...4 {
    let d = spin(start, times: n)
    print(n, d.position, d.locked, d.turns, free(d), d.isFree(1))
}

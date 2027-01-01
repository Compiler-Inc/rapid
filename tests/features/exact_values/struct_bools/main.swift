var s = Switches(a: true, b: false, c: true, d: true, e: false)
for _ in 0..<4 {
    print(on(s), s.a, s.b, s.c, s.d, s.e)
    s = turned(s)
}

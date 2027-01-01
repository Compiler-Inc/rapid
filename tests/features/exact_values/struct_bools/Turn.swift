func turned(_ s: Switches) -> Switches {
    return Switches(a: s.e, b: !s.a, c: s.b, d: !s.c, e: s.d)
}

func on(_ s: Switches) -> Int {
    var n = 0
    if s.a { n += 1 }
    if s.b { n += 10 }
    if s.c { n += 100 }
    if s.d { n += 1000 }
    if s.e { n += 10000 }
    return n
}

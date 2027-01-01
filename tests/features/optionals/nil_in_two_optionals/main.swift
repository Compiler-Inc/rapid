for c in [true, false] {
    print(depth(a(c, nil)), depth(b(c, nil)), depth(d(c, 1)), depth(e(c, 1)), depth(f(c, 1)), depth(g(c, .some(nil))), depth(h(c, nil)))
    print(depth(p(c, nil as Int?)), depth(q(c, nil as Int?)), depth(r(c, 1)), depth(s(c, 1)), depth(t(c, true, nil)), depth(t(c, false, nil)))
}

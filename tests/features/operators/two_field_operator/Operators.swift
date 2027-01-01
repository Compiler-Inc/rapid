func + (l: Pair, r: Pair) -> Pair { return Pair(a: l.a + r.a, b: l.b + r.b) }
func == (l: Pair, r: Pair) -> Bool { return l.a == r.a && l.b == r.b }

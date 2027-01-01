func loop(_ x: consuming N, _ go: () -> Bool) { while go() { look(x); if go() { eat(x); body(); return } }; after() }
func refill(_ x: consuming N, _ go: () -> Bool, _ make: () -> N) { while go() { eat(x); body(); x = make() }; after() }
func ternary(_ c: Bool, _ x: consuming N, _ y: consuming N) -> N { if c { return x }; return y }

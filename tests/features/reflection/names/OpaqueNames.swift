protocol P31 {}; struct S31: P31 { var a = 1 }
func op31() -> some P31 { S31() }; func ops31() -> some Collection<Int> { [1, 2] }
struct H31 { var o: some P31 = S31(); var body: some P31 { op31() } }
func runOpaqueNames() { print(op31(), type(of: op31()), type(of: ops31()), H31(), type(of: H31().body)); for c in Mirror(reflecting: H31()).children { print(c.label!, type(of: c.value)) }; print(op31() is S31, ops31() as? [Int] as Any) }

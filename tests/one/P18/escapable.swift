class K {}
func value(_ f: (Int) -> Int, _ n: Int) -> Int { withoutActuallyEscaping(f) { g in g(n) } }
func throwing(_ f: (Int) throws -> Int, _ n: Int) throws -> Int { try withoutActuallyEscaping(f) { g in try g(n) } }
func nothing(_ f: () -> ()) { withoutActuallyEscaping(f) { g in g() } }
func object(_ f: () -> K) -> K { withoutActuallyEscaping(f) { g in g() } }
func generic<T>(_ f: () -> T) -> T { withoutActuallyEscaping(f) { g in g() } }
func pair(_ f: () throws -> (K, Int)) throws -> (K, Int) { try withoutActuallyEscaping(f) { g in try g() } }
func nested(_ f: () throws -> K, _ h: () throws -> K) throws -> K {
    try withoutActuallyEscaping(f) { g in try withoutActuallyEscaping(h) { i in try i() } }
}

func with<T, R>(_ x: T, _ f: (T) -> R) -> R { f(x) }
func keep<A, B>(_ f: @escaping (A) -> B) -> (A) -> B { f }
func emptyBody(_ n: Int) { with(n) { _ in } }
func statements(_ n: Int, _ f: (Int) -> ()) { with(n) { f($0); f($0) } }
func early(_ n: Int, _ c: Bool) { with(n) { if c { return }; print1($0) } }
func print1(_ n: Int) {}
func kept(_ f: @escaping (Int) -> ()) -> (Int) -> () { keep(f) }
func keptBoth(_ f: @escaping (()) -> ()) -> (()) -> () { keep(f) }
func direct<T>(_ x: T, _ f: @escaping (T) -> ()) -> () -> () { { f(x) } }

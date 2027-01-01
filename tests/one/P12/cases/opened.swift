// library
protocol Q { }
struct R { func take<T>(_ x: T) { } }
func show<T: Q>(_ x: T) { }
func same<T: Q>(_ x: T) -> T { return x }
func two<T: Q, U: Q>(_ n: Int, _ x: T, _ y: U) { }
func one(_ x: any Q) { show(x) }
func back(_ x: any Q) -> any Q { return same(x) }
func both(_ x: any Q, _ n: Int) { two(n, x, x) }
func member(_ r: R, _ x: any Q) { r.take(x) }

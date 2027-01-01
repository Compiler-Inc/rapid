struct N: ~Copyable { let n: Int; deinit { } }
final class R { }
struct Bare: ~Copyable { var m: N; deinit { } }
final class Keeper { var m: N; var r: R; init() { m = N(n: 1); r = R() } }
func eat(_ x: consuming N) { }
func hold(_ x: consuming R) { }

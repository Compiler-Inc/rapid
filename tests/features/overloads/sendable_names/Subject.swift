struct S { var w: () -> Void = { }; func m() { } }
func global() { }
func q(_ g: @escaping @Sendable () -> Void) -> Int { 1 }
func q(_ g: @escaping () -> Void, _ n: Int = 0) -> Int { 2 }
func u(_ g: @escaping @Sendable () -> Void) -> Int { 1 }
func u(_ g: Any) -> Int { 2 }
func x(_ g: @escaping @Sendable () -> Void) -> Int { 1 }
@_disfavoredOverload func x(_ g: @escaping () -> Void, _ n: Int = 0) -> Int { 2 }
func all(_ v: @escaping () -> Void) { print(q(global), u(global), x(global), x(v), q(S().m)) }
func run() { all { } }

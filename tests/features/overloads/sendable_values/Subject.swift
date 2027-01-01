struct S { var w: () -> Void = { }; var s: @Sendable () -> Void = { } }
func p(_ g: @escaping @Sendable () -> Void) -> Int { 1 }
func p(_ g: @escaping () -> Void) -> Int { 2 }
func q(_ g: @escaping @Sendable () -> Void) -> Int { 1 }
func q(_ g: @escaping () -> Void, _ n: Int = 0) -> Int { 2 }
func o(_ g: (@Sendable () -> Void)?) -> Int { 1 }
func o(_ g: (() -> Void)?) -> Int { 2 }
func t(_ g: @escaping @Sendable (Int) -> Void) -> Int { 1 }
func t<T>(_ g: @escaping (T) -> Void) -> Int { 2 }
func u(_ g: @escaping @Sendable () -> Void) -> Int { 1 }
func u(_ g: Any) -> Int { 2 }
func w(_ g: @escaping @Sendable () -> Void, _ x: Int) -> Int { 1 }
func w(_ g: @escaping () -> Void, _ x: Any) -> Int { 2 }
func y(_ g: [@Sendable () -> Void]) -> Int { 1 }
func y(_ g: [() -> Void]) -> Int { 2 }
func all(_ v: @escaping () -> Void, _ s: @escaping @Sendable () -> Void, _ i: @escaping (Int) -> Void, _ n: (() -> Void)?) {
    print(p(v), q(v), q(s), o(n), t(i), u(v), w(v, 1), p(S().w), q(S().s), q(S().w), q { }, u { }, y([v]))
}
func run() { all({ }, { }, { _ in }, nil) }

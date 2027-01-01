protocol Extra {}
protocol Outer { associatedtype A; var a: A { get } }
protocol Sub: Outer where A: Extra {}
func show<T: Extra>(_ t: T) {}
func none<T: Outer, U: Outer>(_ t: T, _ u: U) where T.A == U.A { show(t.a) }
func other<T: Outer, U: Sub>(_ t: T, _ u: U) { show(t.a) }
func fine<T: Outer, U: Sub>(_ t: T, _ u: U) where T.A == U.A { show(t.a) }

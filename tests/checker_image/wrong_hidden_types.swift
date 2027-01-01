protocol Extra {}
protocol Outer { associatedtype A; var a: A { get }; func take(_ a: A) }
struct Out: Outer { var a = 1; func take(_ a: Int) {} }
func out() -> some Outer { Out() }
func more() -> some Outer { Out() }
func show<T: Extra>(_ t: T) {}
func same<T>(_ a: T, _ b: T) {}
let o = out(), m = more()
o.take(o.a)
o.take(1)
show(o.a)
same(o.a, o.a)
same(o.a, m.a)
let number: Int = o.a

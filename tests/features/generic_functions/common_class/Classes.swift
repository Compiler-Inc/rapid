/// The type argument is the nearest class that all arguments are of, whatever the place around the call wants.
class A { var n = 1; var name: String { "A\(n)" } }
class B: A { var m = 2; override var name: String { "B\(n)" } }
class C: B { override var name: String { "C\(n)" } }
class D: B { override var name: String { "D\(n)" } }
class E: A { override var name: String { "E\(n)" } }
class View: B {
    func low(_ other: D?) -> Int { (other ?? self).m }
    func high(_ other: A?) -> A { other ?? self }
}

func pick<T>(_ a: T, _ b: T) -> T { print(T.self, terminator: " "); return b }

func wider(_ a: A?, _ b: B) -> A { return a ?? b }
func narrower(_ a: C?, _ b: B) -> A { a ?? b }
func siblings(_ a: C?, _ b: D) -> A { return a ?? b }
func cousins(_ a: C?, _ b: E) -> A? { return a ?? b }
func member(_ a: C?, _ b: D) -> Int { (a ?? b).n }
func noPlace(_ a: C?, _ b: D) -> String { let v = a ?? b; return "\(type(of: [v]))" }
func three(_ a: B?, _ b: C?, _ c: D) -> A { a ?? b ?? c }
func picked(_ a: B, _ b: C) -> A { pick(a, b) }

/// A closure with several statements is looked at when the literal in front of it has its type.
func counted(_ x: C, _ y: D) -> [A] { return [x, y].map { b in b.m += 1; b.n = b.m; return b } }

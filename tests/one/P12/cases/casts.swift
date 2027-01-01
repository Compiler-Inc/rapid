// library
class A {}
class B: A {}
func soft(_ a: A) -> B? { return a as? B }
func hard(_ a: A) -> B { return a as! B }
func asks(_ a: A) -> Bool { return a is B }
func up(_ b: B) -> A { return b as A }
func pick(_ c: Bool, _ a: Int, _ b: Int) -> Int { return c ? a : b }
func pair(_ p: (Int, Int)) -> Int { return p.1 }
func text() -> String { return "hi" }
func place() -> Int { return #line }
func list(_ a: Int) -> [Int] { return [a, a] }
func empty() -> Int? { return nil }
func type(_ a: A) -> A.Type { return type(of: a) }

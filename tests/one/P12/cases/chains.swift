// library
struct In { var n: Int; var o: Int? }
struct Out { var a: In?; var b: In }
class Obj { weak var next: Obj?; var i: In? ; init() {} }
func read(_ x: Out) -> Int? { return x.a?.n }
func flat(_ x: Out) -> Int? { return x.a?.o }
func force(_ x: Out) -> Int { return x.a!.n }
func set(_ x: inout Out, _ v: Int) { x.a?.n = v }
func add(_ x: inout Out, _ v: Int) { x.a?.n += v }
func put(_ x: inout Out, _ v: Int) { x.a!.n = v }
func swap(_ a: inout Int, _ b: inout Int) { (a, b) = (b, a) }
func drop(_ a: Int) { _ = a }
func deep(_ x: Obj) -> Int? { return x.next?.i?.n }
func wrap(_ x: Int) -> Int? { return x }

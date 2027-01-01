// library
protocol P: AnyObject { var x: Int { get set } }
func number() -> Int { return number() }
func object() -> any P { return object() }
func two(_ a: Int, _ b: inout Int) { }
func both(_ a: inout Int, _ b: inout Int) { }
func late() { two(number(), &object().x) }
func quiet(_ p: any P) { two(number(), &p.x) }
func places(_ a: inout [Int]) { both(&a[number()], &object().x) }
func value(_ f: (Int, inout Int) -> ()) { f(number(), &object().x) }
func tuple(_ a: inout [Int]) { (a[number()], object().x) = (number(), number()) }
func inParens(_ p: any P) { (p.x) += number() }

let folded = 42
var changing = -1
let truth = true
let half = 0.5
let nothing: Int? = nil
let some: Int? = 7
let text = "hello"
var (first, second) = (1, "two")
func make() -> Int { 9 }
let called = make()
private let hiddenOne = make()
struct Space {
    static let shared = Space()
    static var number = 3
    static var computed = make()
}
func use() -> Int { called + changing + hiddenOne + folded }

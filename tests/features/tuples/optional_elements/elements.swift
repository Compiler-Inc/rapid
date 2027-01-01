import Foundation
// An optional element of a tuple where another type is wanted: it is converted, never forced.
class Animal { var name = "animal" }
final class Dog: Animal {}
func wide(_ p: (String?, Int)) -> Any? { let a: Any? = p.0; return a }
func animals(_ all: [(dog: Dog?, id: Foundation.pid_t)]) -> [Animal?] { all.map { $0.dog } }
func compared(_ p: (Int8?, Dog.Type?)) -> (Bool, Bool) { (p.0 == nil, p.1 == nil) }
func deep(_ p: (((Double?, Int), Int), String)) -> Any? { p.0.0.0 }
func changed() -> [Animal?] {
    var p: (Dog?, Int) = (nil, 1)
    let before: Animal? = p.0
    p.0 = Dog()
    return [before, p.0]
}
func forced(_ p: (String?, Int)) -> String { p.0! }
func run() {
    print(wide(("a", 1)) as Any, wide((nil, 1)) as Any)
    print(animals([(Dog(), 1), (nil, 2)]).map { $0?.name ?? "none" })
    print(compared((nil, Dog.self)), compared((1, nil)))
    print(deep((((2.5, 1), 2), "x")) as Any, changed().map { $0 == nil }, forced(("f", 0)))
}

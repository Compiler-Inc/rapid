struct Card { let title: String }
class Animal { func sound() -> String { "..." } }
final class Cat: Animal { override func sound() -> String { "meow" } }
final class Dog: Animal { override func sound() -> String { "woof" } }

protocol Priced { var price: Int { get } }
extension Int: Priced { var price: Int { self } }
extension String: Priced { var price: Int { count } }

func show(_ what: String, _ value: Any) { print(what, type(of: value), value) }
func pick(_ first: Bool, _ n: Int?) -> Any { first ? 1 : n }

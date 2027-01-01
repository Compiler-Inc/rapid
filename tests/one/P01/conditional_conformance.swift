protocol Sized { func size() -> Int }
struct Item: Sized { func size() -> Int { return 3 } }
struct Box<T> { var value: T }
extension Box: Sized where T: Sized { func size() -> Int { return value.size() } }
func measure<S: Sized>(_ s: S) -> Int { return s.size() }
func test(_ b: Box<Item>) -> Int { return measure(b) }

protocol P { func id() -> String }; struct S {}; extension S: P { func id() -> String { "S" } }
struct Box<T> { var t: T }; extension Box: P where T: P { func id() -> String { "Box<\(t.id())>" } }
extension Array: P where Element: P { func id() -> String { "[" + map { $0.id() }.joined(separator: ",") + "]" } }
extension Int: P { func id() -> String { "I\(self)" } }; extension Optional: P where Wrapped: P { func id() -> String { "O" } }
struct Two<A, B> { var a: A; var b: B }; extension Two: P where A: Equatable, B == Int { func id() -> String { "Two" } }
class K<T> { }; extension K: P where T: Hashable { func id() -> String { "K" } }; final class KD: K<Int> {}
func f(_ x: Any) -> String { (x as? any P)?.id() ?? "nil" }

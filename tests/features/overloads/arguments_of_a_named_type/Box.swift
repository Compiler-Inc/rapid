enum Oops: Error { case small }

class Base {}
final class Derived: Base {}

struct Box<T, E: Error> {
    func take<Other: Error>(with r: Result<T, Other>) -> String where E == any Error { "another error, \(r)" }
    func take(with r: Result<T, E>) -> String { "the same error, \(r)" }
}

struct Pair<A> { var a: A }
func see(_ p: Pair<Base>) -> String { "a pair of bases" }
func see<T>(_ p: Pair<T>) -> String { "a pair of \(T.self)" }
func see(_ p: [Base]) -> String { "bases" }

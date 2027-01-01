protocol Named { func name() -> String }
protocol Sized: Named {}
protocol Boxed: Sized {}
protocol Drawn: Named {}
protocol Scene: Drawn, Sized {}
extension Named { func name() -> String { "\(Self.self)" } }

// Two files imply that each of these is Named; the conformance stands in one of them.
struct Early {}
struct Direct {}
struct Later {}
struct Basic {}
struct Around {}
struct Reversed {}
struct Future {}
struct Pair<T> { var first: T }
class Base {}
final class Leaf: Base {}

extension Later: Boxed {}

func label(_ x: any Named) -> String { x.name() }

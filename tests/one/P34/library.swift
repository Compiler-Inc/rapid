// Protocols of the library may get more requirements, so the runtime lays out their tables.
struct Point { var x: Int }
extension Point: CustomStringConvertible { var description: String { "p" } }
struct Failure: Error {}
struct Named: Identifiable { let id: Int }
struct Same { var x: Int }
extension Same: Equatable { static func == (a: Same, b: Same) -> Bool { a.x == b.x } }
struct Counter {}
extension Counter: IteratorProtocol { mutating func next() -> Int? { nil } }
extension Int: Marked { func mark() -> Int { self } }
protocol Marked { func mark() -> Int }

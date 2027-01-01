// library
let first: Int = 1
nonisolated(unsafe) var maybe: Int?

struct Outer {
  nonisolated(unsafe) static var shared: Int = 4
  struct Inner { static let deep: Int = 5 }
  enum E { case a, b(Int) }
}
func read() -> Int { return first }
func stat() -> Int { return Outer.shared }
func some() -> Outer.E { return .b(6) }
func none() -> Outer.E { return .a }

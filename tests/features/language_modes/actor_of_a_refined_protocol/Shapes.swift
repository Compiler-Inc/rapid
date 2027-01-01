import Foundation

@MainActor protocol Named { var name: String { get } }

/// In language mode 5 these take no actor from the protocol above, and what conforms to them does.
protocol Shape: Named {
    var sides: Int { get set }
    func area() -> Int
}
protocol Solid: Shape { var height: Int { get } }

extension Shape {
    var doubled: Int { sides * 2 }
}

struct Box: Solid {
    var name = "box"
    var sides = 4
    var height = 3
    func area() -> Int { sides * height }
    func isolated() -> String { "\(name) \(Thread.isMainThread)" }
}

/// An extension that states the conformance puts nothing on the actor.
struct Dot {}
extension Dot: Shape {
    var name: String { "dot" }
    var sides: Int { get { 1 } set {} }
    func area() -> Int { 0 }
}

class Base { var tag = "base" }
@MainActor class Screen: Base { var title = "screen" }
protocol Titled: Screen { var subtitle: String { get } }
final class Page: Screen, Titled { var subtitle: String { "page of \(title)" } }

#if swift(>=6)
@MainActor func measure(_ shape: inout any Shape) -> Int {
    shape.sides += 1
    return shape.area() + shape.doubled
}
@MainActor func height<S: Solid>(_ solid: S) -> Int { solid.height * solid.sides }
@MainActor func dot(_ dot: Dot) -> Int { dot.sides + dot.area() }
@MainActor func subtitle(_ page: any Titled) -> String { page.subtitle }
#else
func measure(_ shape: inout any Shape) -> Int {
    shape.sides += 1
    return shape.area() + shape.doubled
}
func height<S: Solid>(_ solid: S) -> Int { solid.height * solid.sides }
func dot(_ dot: Dot) -> Int { dot.sides + dot.area() }
func subtitle(_ page: any Titled) -> String { page.subtitle }
#endif

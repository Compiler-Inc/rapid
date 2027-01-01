// A leading dot names a member of the parameter's type. Of a chain only the end is the argument: its base has a type of its own.
protocol Shape { func area() -> Double }

protocol Insettable: Shape {
    associatedtype Inset: Insettable
    func inset(by distance: Double) -> Inset
}

struct Disc: Insettable {
    var radius: Double
    func area() -> Double { radius }
    func inset(by distance: Double) -> some Insettable { Disc(radius: radius - distance) }
}

struct Tile: Insettable {
    var side: Double
    func area() -> Double { side * side }
    func inset(by distance: Double) -> Tile { Tile(side: side - distance) }
}

struct Turned<Content: Shape>: Shape {
    var content: Content
    func area() -> Double { -content.area() }
}

extension Shape {
    func turned() -> Turned<Self> { Turned(content: self) }
}

extension Shape where Self == Disc {
    static var disc: Disc { Disc(radius: 9) }
    static func disc(_ radius: Double) -> Disc { Disc(radius: radius) }
}

extension Shape where Self == Tile {
    static var tile: Tile { Tile(side: 3) }
}

func cut<S: Shape>(_ shape: S) -> String { "\(S.self) \(shape.area())" }
func cutSome(_ shape: some Shape, times: Int = 1) -> String { "\(type(of: shape)) \(shape.area() * Double(times))" }

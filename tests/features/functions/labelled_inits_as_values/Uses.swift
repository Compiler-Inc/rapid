func labelled(_ numbers: [Int]) -> [Point] { numbers.map(Point.init(_:)) }
func pairs(_ all: [(Int, String)]) -> [Point] { all.map(Point.init(x:name:)) }
func parsed(_ texts: [String]) -> [Point] { texts.compactMap(Point.init(text:)) }
func levels(_ texts: [String]) -> [Level] { texts.compactMap(Level.init(rawValue:)) }
func shapes(_ sides: [Int]) -> [Int] { sides.map(Shape.init(sides:)).map(\.sides) }
func squares(_ all: [Bool]) -> [Int] { all.map(Shape.init(square:)).map(\.sides) }
func make<M: Made>(_ type: M.Type, _ seeds: [Int]) -> [M] { seeds.map(M.init(seed:)) }

struct Factory {
    var make: (Int, String) -> Point = Point.init(x:name:)
    var level: (String) -> Level? = Level.init(rawValue:)
}

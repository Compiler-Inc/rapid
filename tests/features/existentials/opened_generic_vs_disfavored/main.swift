protocol Handler {}

struct SimpleHandler: Handler {
    let id: Int
}

struct PosA { static let last = PosA() }
struct PosB { static let last = PosB() }

struct Pipeline {
    var chosen = ""
    @_disfavoredOverload
    mutating func add(_ h: Handler, pos: PosA = .last) { chosen = "disfavoredA" }
    mutating func add<T: Handler>(_ h: T, pos: PosA = .last) { chosen = "generic:\(type(of: h))" }
    @_disfavoredOverload
    mutating func add(_ h: Handler, pos: PosB = .last) { chosen = "disfavoredB" }
}

func makeHandler(_ id: Int) -> any Handler {
    SimpleHandler(id: id)
}

var pipe = Pipeline()
pipe.add(makeHandler(7))
print(pipe.chosen)

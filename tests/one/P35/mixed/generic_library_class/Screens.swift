import Kit

enum Tap { case open, close(Int) }
struct Oops: Error {}

final class Counter: Presenter<Int, Tap, String> {
    var closed = 0
    init() { super.init(state: 1) }
    override func take(_ action: Tap) {
        super.take(action)
        switch action {
        case .open: set(state + 10); events.send("open")
        case .close(let by): closed += by; events.send("close")
        }
    }
    override func failed(_ error: any Error) -> String { "own " + super.failed(error) }
    override var title: String { "counter \(state)" }
    override class func name() -> String { "counter of " + super.name() }
}

class Lower<T>: Middle<T> {
    var last: T?
    override func take(_ action: T) { last = action; super.take(action) }
    func fresh() -> String { "fresh \(limit)" }
}

final class Lowest: Lower<String> {
    override func fresh() -> String { "lowest " + super.fresh() }
    override var limit: Int { get { super.limit + 1 } set { super.limit = newValue * 2 } }
}

final class Square: Shape {
    let name: String
    init(name: String) { self.name = name; super.init(size: 4) }
    override func area() -> Int { super.area() + 1 }
}

final class Named: Shape { let name = "named", more = 5 }

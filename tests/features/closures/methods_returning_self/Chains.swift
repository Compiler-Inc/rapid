class Signal<Value> {
    private var handlers: [(Value) -> Void] = []
    required init() {}

    @discardableResult
    func observe(_ handler: @escaping (Value) -> Void) -> Self {
        handlers.append(handler)
        return self
    }

    func configured(_ change: (Signal<Value>) -> Void) -> Self {
        change(self)
        return self
    }

    func send(_ value: Value) { handlers.forEach { $0(value) } }
}

final class NamedSignal: Signal<Int> {
    var name = "none"
    func named(_ name: String) -> Self {
        self.name = name
        return self
    }
}

protocol Counting: AnyObject { var count: Int { get set } }

extension Counting {
    func changed(_ change: (Self) -> Void) -> Self {
        change(self)
        return self
    }
    func increased() -> Self {
        count += 1
        return self
    }
}

final class Counter: Counting {
    var count = 0
    var note = ""
}

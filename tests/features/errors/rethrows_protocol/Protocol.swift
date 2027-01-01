struct Fault: Error, Equatable {
    let code: Int
}

@rethrows
protocol Mechanism {
    associatedtype Output
    func get() throws -> Output
}

extension Mechanism {
    func rethrowError() rethrows -> Never {
        _ = try rethrowGet()
        fatalError("unreachable error path")
    }

    func rethrowGet() rethrows -> Output {
        return try get()
    }
}

extension Result: Mechanism {}

struct Plain: Mechanism {
    let value: Int
    func get() -> Int { value }
}

struct Failing: Mechanism {
    let code: Int
    func get() throws -> Int { throw Fault(code: code) }
}

struct Infallible: Mechanism {
    let value: Int
    func get() throws(Never) -> Int { value }
}

struct Box<T, E: Error>: Mechanism {
    let result: Result<T, E>
    func get() throws(E) -> T { try result.get() }
}

struct Outer<T> {
    struct Inner<E: Error>: Mechanism {
        let result: Result<T, E>
        func get() throws(E) -> T { try result.get() }
    }
}

struct Conditional<T> {
    let value: T
}

extension Conditional: Mechanism where T == Int {
    func get() -> Int { value }
}

@rethrows
protocol Defaulted {
    func fetch() throws -> Int
}

extension Defaulted {
    func fetch() -> Int { 7 }
    func run() rethrows -> Int { try fetch() }
}

struct UsesDefault: Defaulted {}

struct OverridesThrowing: Defaulted {
    func fetch() throws -> Int { throw Fault(code: 9) }
}

@rethrows
protocol Initializable {
    init(_ value: Int) throws
}

extension Initializable {
    static func make(_ value: Int) rethrows -> Self { try Self(value) }
}

struct PlainInit: Initializable {
    let value: Int
    init(_ value: Int) { self.value = value }
}

struct ThrowingInit: Initializable {
    let value: Int
    init(_ value: Int) throws {
        if value < 0 { throw Fault(code: value) }
        self.value = value
    }
}

class PlainBase: Mechanism {
    let value: Int
    init(_ value: Int) { self.value = value }
    func get() -> Int { value }
}

class PlainChild: PlainBase {}

class GenericBase<T, E: Error>: Mechanism {
    let result: Result<T, E>
    init(_ result: Result<T, E>) { self.result = result }
    func get() throws(E) -> T { try result.get() }
}

class NeverChild: GenericBase<Int, Never> {}

class FaultChild: GenericBase<Int, Fault> {}

protocol SubMechanism: Mechanism {}

struct SubPlain: SubMechanism {
    let value: Int
    func get() -> Int { value }
}

func forward<M: Mechanism>(_ value: M) rethrows -> M.Output {
    try value.rethrowGet()
}

func forwardSendable<M: Mechanism & Sendable>(_ value: M) rethrows -> M.Output {
    try value.rethrowGet()
}

func forwardOpaque(_ value: some Mechanism) rethrows -> Int {
    _ = try value.rethrowGet()
    return 1
}

func caught(_ body: () throws -> Any) -> String {
    do {
        return "ok:\(try body())"
    } catch let fault as Fault {
        return "fault:\(fault.code)"
    } catch {
        return "error"
    }
}

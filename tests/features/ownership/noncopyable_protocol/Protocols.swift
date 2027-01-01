public protocol Stepper: ~Copyable {
    mutating func step() -> Int
}

@available(macOS 26.0, iOS 26.0, *)
public protocol Scoped: ~Escapable {
    func tag() -> Int
}

@available(macOS 26.0, iOS 26.0, *)
public protocol Both: ~Copyable, ~Escapable {
    func code() -> Int
}

public protocol TypedStepper: ~Copyable {
    associatedtype Failure: Error
    mutating func run() throws(Failure) -> Int
}

enum StepErr: Error { case done }

struct Counter: ~Copyable, Stepper, TypedStepper {
    var value: Int
    mutating func step() -> Int {
        value += 1
        return value
    }
    mutating func run() throws(StepErr) -> Int {
        if value >= 2 { throw .done }
        return step()
    }
}

@available(macOS 26.0, iOS 26.0, *)
struct Handle: ~Escapable, Scoped, Both {
    let n: Int
    @_lifetime(immortal)
    init(n: Int) { self.n = n }
    func tag() -> Int { n }
    func code() -> Int { n * 2 }
}

func advance<S: Stepper & ~Copyable>(_ s: inout S) -> Int { s.step() }

@available(macOS 26.0, iOS 26.0, *)
func checkNoncopyableProtocols() -> String {
    var c = Counter(value: 0)
    let a = advance(&c)
    var b = -1
    do {
        b = try c.run()
    } catch {
        b = -2
    }
    var d = -1
    do {
        d = try c.run()
    } catch {
        d = -2
    }
    let h = Handle(n: 5)
    return "\(a) \(b) \(d) \(h.tag()) \(h.code())"
}

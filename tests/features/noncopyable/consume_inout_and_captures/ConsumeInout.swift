public struct Holder {
    public var items: [Int]
    public init(items: [Int]) { self.items = items }

    public mutating func takeAndReset() -> Holder {
        let old = consume self
        self = Holder(items: [99])
        return old
    }

    public var countProp: Int {
        get { items.count }
        set {
            var tmp = consume self
            tmp.items.append(newValue)
            self = tmp
        }
    }
}

public func takeInoutString(_ s: inout String) -> String {
    let old = consume s
    s = "reset"
    return old
}

public func takeInoutGeneric<T>(_ x: inout T, replacement: T) -> T {
    let old = consume x
    x = replacement
    return old
}

public struct FailError: Error {}

public func mayThrowInout(_ x: inout [Int], fail: Bool) throws -> [Int] {
    let old = consume x
    if fail {
        x = [-1]
        throw FailError()
    }
    x = [old.count]
    return old
}

func runClosure(_ f: () -> Void) { f() }

struct Token: ~Copyable {
    var label: String
    deinit {}
}

func takeCapturedInout(_ s: inout String) -> String {
    var captured = ""
    runClosure {
        let moved = consume s
        captured = moved
        s = "inout-after"
    }
    return captured
}

public func runConsumeTests() -> String {
    var h = Holder(items: [1, 2, 3])
    h.countProp = 4
    let oldH = h.takeAndReset()

    var s = "hello"
    let oldS = takeInoutString(&s)

    var arr = [5, 6]
    let oldArr = takeInoutGeneric(&arr, replacement: [7])

    var a1 = [10, 20]
    let r1 = (try? mayThrowInout(&a1, fail: false)) ?? []
    var a2 = [30, 40]
    var threw = false
    do {
        _ = try mayThrowInout(&a2, fail: true)
    } catch {
        threw = true
    }

    let c: (inout String) -> String = { x in
        let old = consume x
        x = "after"
        return old
    }
    var cs = "before"
    let cr = c(&cs)

    var capVar = "v1"
    var capGot = ""
    runClosure {
        let moved = consume capVar
        capGot = moved
        capVar = "v2"
    }

    var capIn = "in1"
    let capInGot = takeCapturedInout(&capIn)

    var tok = Token(label: "t1")
    var tokGot = ""
    runClosure {
        let moved = consume tok
        tokGot = moved.label
        tok = Token(label: "t2")
    }

    return "\(oldH.items) \(h.items) \(oldS)/\(s) \(oldArr)/\(arr) \(r1)/\(a1)/\(a2)/\(threw) \(cr)/\(cs) \(capGot)/\(capVar) \(capInGot)/\(capIn) \(tokGot)/\(tok.label)"
}

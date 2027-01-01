@propertyWrapper
struct Noted<T> {
    var wrappedValue: T
    var note: String
    init(note: String, _ v: T) { wrappedValue = v; self.note = note }
    var projectedValue: String { note }
}

/* These count only where the call is written. */
extension Noted where T == Int {
    init() { self.init(note: "empty", 9) }
}
extension Noted {
    init(wrappedValue: T) { self.init(note: "value", wrappedValue) }
}

@propertyWrapper
final class Kept {
    var wrappedValue: Int
    init(wrappedValue: Int = 5) { self.wrappedValue = wrappedValue }
}

struct Notes {
    @Noted() var a: Int
    @Noted var b = "text"
    @Noted(note: "args", 4) var c
    @Kept var d
    @Kept var e: Int
    @Kept var f = 7
}
struct Needed {
    @Noted var a: Int
    var k = 1
}

func notes() -> [String] {
    var n = Notes()
    n.a += 1
    n.d = 6
    let m = Needed(a: Noted(note: "given", 3), k: 2)
    return ["\(n.a) \(n.$a)", "\(n.b) \(n.$b)", "\(n.c + 1) \(n.$c)", "\(n.d) \(n.e) \(n.f)", "\(m.a) \(m.$a) \(m.k)"]
}

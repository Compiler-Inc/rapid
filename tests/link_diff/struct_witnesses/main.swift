import Foundation

struct Weak { weak var ref: Ref? }
nonisolated(unsafe) var made: [Weak] = []
nonisolated var live: Int { made.reduce(0) { $0 + ($1.ref == nil ? 0 : 1) } }
@inline(never) func ref(_ n: Int) -> Ref {
    let r = Ref(n: n)
    made.append(Weak(ref: r))
    return r
}

@inline(never) func isNil<T>(_ x: T?) -> Bool { x == nil }
@inline(never) func wrap<T>(_ x: T) -> T? { x }
@inline(never) func none<T>(_ x: T) -> T? { nil }
@inline(never) func deep<T>(_ x: T) -> [T????] {
    [.some(.some(.some(.some(x)))), .some(.some(.some(nil))), .some(.some(nil)), .some(nil), nil]
}
@inline(never) func depth<T>(_ x: T????) -> Int {
    guard let a = x else { return 0 }
    guard let b = a else { return 1 }
    guard let c = b else { return 2 }
    return c == nil ? 3 : 4
}

enum Many<T> { case p(T), a, b, c, d }
@inline(never) func many<T>(_ x: T) -> String {
    let v: [Many<T>] = [.a, .p(x), .b, .c, .p(x), .d]
    return v.map { switch $0 { case .p: "p"; case .a: "a"; case .b: "b"; case .c: "c"; case .d: "d" } }.joined()
}

/// Flags and number of spare values in the value witness table.
func witness<T>(_ t: T.Type) -> String {
    let m = unsafeBitCast(t as Any.Type, to: UnsafePointer<UnsafePointer<UInt32>>.self)
    return String(m[-1][20], radix: 16) + ":" + String(m[-1][21])
}

/// Every way to copy, move, assign and destroy, with the number of live objects after each step.
@inline(never) func memory<T>(_ x: T, _ y: T) -> [Int] {
    var counts: [Int] = []
    let p = UnsafeMutablePointer<T>.allocate(capacity: 3), q = UnsafeMutablePointer<T>.allocate(capacity: 3)
    p.initialize(repeating: x, count: 3)
    q.initialize(from: p, count: 3)
    counts.append(live)
    q.update(repeating: y, count: 2)
    q.update(from: p, count: 1)
    p.update(from: p, count: 3)
    counts.append(live)
    p.moveUpdate(from: q, count: 3)
    q.moveInitialize(from: p, count: 3)
    counts.append(live)
    var boxes: [Any] = [q[0], q[1], q[2]]
    let copy = boxes
    boxes[0] = y
    boxes.removeLast()
    counts.append(copy.count + boxes.count)
    q.deinitialize(count: 3)
    p.deallocate()
    q.deallocate()
    return counts
}

func check<T>(_ name: String, _ make: (Int) -> T, _ show: (T) -> String) {
    let before = live
    do {
        let x = make(1), y = make(5)
        var n = 0
        for _ in [x, y, x] { n += 1 }
        print(name, n, isNil(wrap(x)), isNil(none(x)), deep(x).map(depth), many(x), memory(x, y), show(x), show(y))
        print(" ", MemoryLayout<T>.size, MemoryLayout<T?>.size, MemoryLayout<T????>.size, MemoryLayout<Many<T>>.size,
              witness(T.self))
        let any: Any = x
        let again = [any, y]
        print(" ", show(again[0] as! T), show(again[1] as! T))
    }
    print("  left", live - before)
}

func text(_ n: Int) -> String { "a text that needs a heap buffer, number \(n)" }
let day = Date(timeIntervalSince1970: 9), id = UUID(uuidString: "00000000-0000-0000-0000-0000000000FF")!

/// Compiled code that knows the type meets the witnesses in both directions.
func known() {
    let r = Row(a: ref(1), b: ref(2), c: text(3), d: nil, e: 4)
    for u in [r, r] { print(u.a.n, u.b?.n ?? -1, u.c, u.d == nil, u.e, terminator: " ") }
    print(none(r) == nil, wrap(r) != nil, isNil(Row?.none), isNil(Optional(r)), deep(r)[1]!!! == nil)
    let t = MaybeText(a: nil, b: 1)
    for u in [t, t] { print(u.a == nil, u.b, terminator: " ") }
    print(none(t) == nil, wrap(t) != nil, isNil(MaybeText?.none), isNil(Optional(t)), deep(t)[1]!!! == nil)
    let b = TwoBools(a: true, b: nil)
    for u in [b, b] { print(u.a, u.b == nil, terminator: " ") }
    print(none(b) == nil, wrap(b) != nil, isNil(TwoBools?.none), isNil(Optional(b)), deep(b)[1]!!! == nil)
    let i = MaybeInt(a: nil, b: 1 << 40)
    for u in [i, i] { print(u.a == nil, u.b, terminator: " ") }
    print(none(i) == nil, wrap(i) != nil, isNil(MaybeInt?.none), isNil(Optional(i)), deep(i)[1]!!! == nil)
    let d = DateTexts(a: day, b: nil, c: text(4))
    for u in [d, d] { print(u.a.timeIntervalSince1970, u.b == nil, u.c, terminator: " ") }
    print(none(d) == nil, wrap(d) != nil, isNil(DateTexts?.none), isNil(Optional(d)), deep(d)[1]!!! == nil)
    let s = IdRef(a: id, b: ref(8))
    for u in [s, s] { print(u.a, u.b.n, terminator: " ") }
    print(none(s) == nil, wrap(s) != nil, isNil(IdRef?.none), isNil(Optional(s)), deep(s)[1]!!! == nil)
}

check("Row", { Row(a: ref($0), b: ref($0 + 1), c: text($0), d: nil, e: 4) }, { "\($0.a.n) \($0.b!.n) \($0.c) \($0.d == nil)" })
check("MaybeRef", { MaybeRef(a: $0 == 1 ? nil : ref($0)) }, { "\($0.a?.n ?? -1)" })
check("IntBool", { IntBool(a: $0, b: $0 == 1) }, { "\($0)" })
check("IntMaybeBool", { IntMaybeBool(a: $0, b: $0 == 1 ? nil : true) }, { "\($0)" })
check("MaybeText", { MaybeText(a: $0 == 1 ? nil : text($0), b: $0) }, { "\($0)" })
check("MaybeInt", { MaybeInt(a: $0 == 1 ? nil : $0, b: $0) }, { "\($0)" })
check("TwoBools", { TwoBools(a: $0 == 1, b: $0 == 1 ? nil : true) }, { "\($0)" })
check("RefAndText", { RefAndText(a: $0 == 1 ? nil : ref($0), b: text($0)) }, { "\($0.a?.n ?? -1) \($0.b!)" })
check("Nested", { Nested(a: $0, b: MaybeText(a: text($0), b: 2), c: MaybeRef(a: ref($0))) }, { "\($0.b) \($0.c.a!.n)" })
check("Four", { Four(a: $0, b: 2, c: 3, d: 4) }, { "\($0)" })
check("FiveBool", { FiveBool(a: $0, b: 2, c: 3, d: 4, e: $0 == 1) }, { "\($0)" })
check("DateInt", { DateInt(a: day, b: $0) }, { "\($0.a.timeIntervalSince1970) \($0.b)" })
check("DateText", { DateText(a: day, b: text($0)) }, { "\($0.a.timeIntervalSince1970) \($0.b)" })
check("TextDate", { TextDate(a: $0 == 1 ? nil : text($0), b: day) }, { "\($0.a ?? "-") \($0.b.timeIntervalSince1970)" })
check("IdRef", { IdRef(a: id, b: ref($0)) }, { "\($0.a) \($0.b.n)" })
check("RefId", { RefId(a: $0 == 1 ? nil : ref($0), b: id) }, { "\($0.a?.n ?? -1) \($0.b)" })
check("IdBool", { IdBool(a: id, b: $0 == 1) }, { "\($0)" })
check("TextDateBool", { TextDateBool(a: text($0), b: day, c: $0 == 1) }, { "\($0.a) \($0.b.timeIntervalSince1970) \($0.c)" })
check("DateTexts", { DateTexts(a: day, b: $0 == 1 ? nil : text($0), c: text(7)) }, { "\($0.a.timeIntervalSince1970) \($0.b ?? "-") \($0.c)" })
known()
print("end", live)

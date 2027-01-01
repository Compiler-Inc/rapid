// What both tests need to hand stock values to our functions and to look at what comes back.
import Foundation

nonisolated(unsafe) var live = 0
nonisolated(unsafe) var failures = 0
nonisolated(unsafe) var checks = 0

// ---- Calling ----

typealias Function = @convention(c) (UnsafeMutableRawPointer, UnsafeMutableRawPointer) -> Int
func find(_ name: String) -> UnsafeMutableRawPointer {
    guard let p = dlsym(UnsafeMutableRawPointer(bitPattern: -2), name) else { print("missing: \(name)"); exit(2) }
    return p
}
func call(_ name: String, _ to: UnsafeMutableRawPointer, _ from: UnsafeMutableRawPointer) -> Int {
    unsafeBitCast(find(name), to: Function.self)(to, from)
}
func check(_ ok: Bool, _ what: @autoclosure () -> String) {
    checks += 1
    if !ok { failures += 1; if failures < 40 { print("FAILED \(what())") } }
}
func room<T>(_ type: T.Type) -> UnsafeMutablePointer<T> {
    let raw = UnsafeMutableRawPointer.allocate(byteCount: max(256, MemoryLayout<T>.size), alignment: 16)
    memset(raw, 0xA5, max(256, MemoryLayout<T>.size))
    return raw.assumingMemoryBound(to: T.self)
}
func bytes(_ p: UnsafeRawPointer, _ n: Int) -> String {
    (0..<n).map { String(p.load(fromByteOffset: $0, as: UInt8.self), radix: 16) }.joined(separator: " ")
}
// Nothing may be alive afterwards that was not before.
func balanced(_ what: String, _ body: () -> Void) {
    if getenv("TRACE") != nil { print(what) }
    let before = live
    autoreleasepool { body() }
    check(live == before, "\(what): \(live - before) objects too many")
}

// ---- Every type ----

func values<T>(_ name: String, _ make: @escaping () -> [T], registers: Bool = true, same: @escaping (T, T) -> Bool) {
    balanced(name) {
        let samples = make()
        for (i, x) in samples.enumerated() {
            let y = samples[(i + 1) % samples.count]
            let a = room(T.self), b = room(T.self)
            func expect(_ p: UnsafeMutablePointer<T>, _ v: T, _ what: String) {
                check(same(p.pointee, v), "\(what) \(name), sample \(i)")
            }
            a.initialize(to: x)
            _ = call("copy " + name, b, a)
            expect(b, x, "copy")
            a.pointee = y
            _ = call("assign " + name, b, a)
            expect(b, y, "assign")
            _ = call("assign " + name, b, b)
            expect(b, y, "assign to itself")
            _ = call("destroy " + name, b, b)
            _ = call("take " + name, b, a)
            expect(b, y, "take")
            a.initialize(to: x)
            _ = call("takeAssign " + name, b, a)
            expect(b, x, "takeAssign")
            if MemoryLayout<T>.size > 0 && !name.contains("T") && name != "Generic" {
                _ = call("onStack " + name, a, b)
                expect(a, x, "onStack")
                a.deinitialize(count: 1)
            }
            if registers {
                _ = call("pass " + name, a, b)
                expect(a, x, "pass")
                a.deinitialize(count: 1)
            }
            b.deinitialize(count: 1)
        }
    }
}

// ---- Enums: what a case is, how it is made and what is inside, all by the stock compiler ----

struct Case<E> {
    let value: E
    let store: ((UnsafeMutableRawPointer) -> Void)?       // the payload
    let matches: ((UnsafeMutableRawPointer) -> Bool)?     // looks at a payload and destroys it
    init(_ value: E) { self.value = value; store = nil; matches = nil }
    init<V>(_ value: E, _ payload: V, _ same: @escaping (V, V) -> Bool) {
        self.value = value
        store = { $0.assumingMemoryBound(to: V.self).initialize(to: payload) }
        matches = { p in same(p.assumingMemoryBound(to: V.self).move(), payload) }
    }
}
// The runtime's number of the case: the function getEnumTag in the witness table in front of the metadata.
func stockTag<E>(_ value: E) -> Int {
    let type = unsafeBitCast(E.self as Any.Type, to: UnsafePointer<UnsafeRawPointer>.self), p = room(E.self)
    p.initialize(to: value)
    defer { p.deinitialize(count: 1) }
    let function = type[-1].load(fromByteOffset: 88, as: UnsafeRawPointer.self)
    return Int(unsafeBitCast(function, to: (@convention(c) (UnsafeRawPointer, UnsafeRawPointer) -> UInt32).self)(p, type))
}
// All bits that the stock compiler writes, whatever was in the memory before.
func sameBits<E>(_ ours: UnsafePointer<E>, _ stock: UnsafePointer<E>, _ value: E) -> Bool {
    let size = MemoryLayout<E>.size, one = room(E.self), a = UnsafeRawPointer(ours), b = UnsafeRawPointer(stock), c = UnsafeRawPointer(one)
    memset(one, 0xFF, size)
    one.initialize(to: value)
    defer { one.deinitialize(count: 1) }
    return (0..<size).allSatisfy {
        let zeros = b.load(fromByteOffset: $0, as: UInt8.self), ones = c.load(fromByteOffset: $0, as: UInt8.self)
        return (a.load(fromByteOffset: $0, as: UInt8.self) ^ zeros) & ~(zeros ^ ones) == 0
    }
}
func cases<E>(_ name: String, _ make: @escaping () -> [Case<E>], tags: [Int]? = nil, fixed: Bool = true, exact: Bool = true,
              same: @escaping (E, E) -> Bool) {
    balanced("cases of " + name) {
        let all = make(), size = MemoryLayout<E>.size
        let known = tags ?? all.map { stockTag($0.value) }
        for (i, c) in all.enumerated() {
            let stock = room(E.self), ours = room(E.self), payload = room((Int, Int, Int, Int).self)
            let raw = UnsafeMutableRawPointer(payload)
            memset(stock, 0, size)
            stock.initialize(to: c.value)
            check(call("tag " + name, ours, stock) == known[i], "tag of case \(i) of \(name): \(call("tag " + name, ours, stock)), \(bytes(stock, size))")
            for how in fixed ? ["inject", "make"] : ["inject"] {
                c.store?(raw)
                _ = call("\(how)\(i) \(name)", ours, raw)
                check(same(ours.pointee, c.value), "\(how)\(i) \(name)")
                if exact { check(sameBits(ours, stock, c.value), "bits of \(how)\(i) \(name): \(bytes(ours, size)), stock \(bytes(stock, size))") }
                ours.deinitialize(count: 1)
            }
            if let matches = c.matches {
                for how in fixed ? ["take", "data"] : ["take"] {
                    ours.initialize(to: c.value)
                    _ = call("\(how)\(i) \(name)", raw, ours)
                    check(matches(raw), "\(how)\(i) \(name)")
                }
            }
            check(call("select " + name, raw, stock) == 100 + i, "select \(i) \(name)")
            check(call("switchAddr " + name, raw, stock) == 1001 + i, "switchAddr \(i) \(name)")
            if fixed {
                check(call("switch " + name, raw, stock) == 1001 + i, "switch \(i) \(name)")
                if let matches = c.matches { check(matches(raw), "payload of switch \(i) \(name)") }
            }
            for only in 0..<min(all.count, 8) {
                let want = only == i || all.count == 1 ? 1001 : 1002
                check(call("switchAddr\(only) " + name, raw, stock) == want, "switchAddr\(only) of case \(i) of \(name)")
                if fixed {
                    check(call("switch\(only) " + name, raw, stock) == want, "switch\(only) of case \(i) of \(name)")
                    if want == 1001 { if let matches = c.matches { check(matches(raw), "payload of switch\(only) \(name)") } }
                    else { check(same(raw.assumingMemoryBound(to: E.self).move(), c.value), "default of switch\(only) \(name)") }
                }
            }
            stock.deinitialize(count: 1)
        }
    }
}


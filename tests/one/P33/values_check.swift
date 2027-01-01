// The functions of our value witness tables against those of swiftc, with real values. test_values.c links this with the
// types of the test, compiled by swiftc, and with our tables for them.
import Foundation

typealias Raw = UnsafeMutableRawPointer
typealias Three = @convention(c) (Raw, Raw, UnsafeRawPointer) -> Raw
typealias End = @convention(c) (Raw, UnsafeRawPointer) -> Void
typealias Get = @convention(c) (Raw, UInt32, UnsafeRawPointer) -> UInt32
typealias Store = @convention(c) (Raw, UInt32, UInt32, UnsafeRawPointer) -> Void
typealias Tag = @convention(c) (Raw, UnsafeRawPointer) -> UInt32
typealias Project = @convention(c) (Raw, UnsafeRawPointer) -> Void
typealias Inject = @convention(c) (Raw, UInt32, UnsafeRawPointer) -> Void

nonisolated(unsafe) var live = 0, failures = 0, checks = 0
final class C: P, Q { let n: Int; init(_ n: Int = 7) { self.n = n; live += 1 }; deinit { live -= 1 } }
class O: NSObject, OP { override init() { super.init(); live += 1 }; deinit { live -= 1 } }
struct Small: P, Error { var c = C(1) }
struct Large: P, Error { var a = C(2), b = C(3), c = C(4), d = 5 }
@inline(never) func fn(_ c: C) -> () -> Void { { _ = c } }
@inline(never) func block(_ c: C) -> @convention(block) () -> Void { { _ = c } }
nonisolated(unsafe) let kept = C(9), keptO = O()

@_silgen_name("swift_release") func release(_ box: UnsafeRawPointer)

struct Table {
    let p: UnsafeRawPointer
    func f<T>(_ i: Int, _: T.Type) -> T { p.load(fromByteOffset: i * 8, as: T.self) }
    var size: Int { p.load(fromByteOffset: 0x40, as: Int.self) }
    var stride: Int { p.load(fromByteOffset: 0x48, as: Int.self) }
    var flags: UInt32 { p.load(fromByteOffset: 0x50, as: UInt32.self) }
    var extra: UInt32 { p.load(fromByteOffset: 0x54, as: UInt32.self) }
}

func ours(_ name: String) -> Table? {
    guard var p = dlsym(dlopen(nil, 0), "our_tables").map({ UnsafeRawPointer($0) }) else { return nil }
    while let n = p.load(as: UnsafePointer<CChar>?.self) {
        if String(cString: n) == name { return Table(p: p.load(fromByteOffset: 8, as: UnsafeRawPointer.self)) }
        p += 16
    }
    return nil
}

func hex(_ p: Raw, _ n: Int) -> String { (0..<n).map { String(format: "%02x", p.load(fromByteOffset: $0, as: UInt8.self)) }.joined() }
func room(_ n: Int, _ fill: UInt8 = 0xA5) -> Raw {
    let p = Raw.allocate(byteCount: n + 32, alignment: 16)
    memset(p, Int32(fill), n + 32)
    return p
}

/* What was done last, for a crash. */
nonisolated(unsafe) var doing: (StaticString, Int) = ("", 0)
nonisolated(unsafe) var current = ""
func crashed(_ n: Int32) {
    print("FAIL \(current): signal \(n) in \(doing.0) of value \(doing.1)")
    exit(1)
}
/* `none`: what swiftc's own code writes for the nil of an Optional of the type. */
func check<T>(_ name: String, none: [UInt8], _ make: () -> [T]) {
    _ = (kept, keptO)
    let before = live
    current = name
    setvbuf(stdout, nil, _IONBF, 0)
    for n in [SIGSEGV, SIGBUS, SIGABRT, SIGTRAP, SIGILL] { signal(n, crashed) }
    func fail(_ what: String) { failures += 1; print("FAIL \(name): \(what)") }
    func same<V: Equatable>(_ what: @autoclosure () -> String, _ stock: V, _ our: V) {
        checks += 1
        if stock != our { fail("\(what()): swiftc \(stock), ours \(our)") }
    }
    let meta = unsafeBitCast(T.self as Any.Type, to: UnsafeRawPointer.self)
    let s = Table(p: meta.load(fromByteOffset: -8, as: UnsafeRawPointer.self))
    guard let o = ours(name) else { fail("no table"); return }
    same("size", s.size, o.size)
    same("stride", s.stride, o.stride)
    same("flags", String(s.flags, radix: 16), String(o.flags, radix: 16))
    same("extra", s.extra, o.extra)
    if s.size != o.size || s.flags != o.flags { return }
    let size = s.size, isEnum = s.flags & 0x200000 != 0, takable = s.flags & 0x100000 == 0
    /* Where the best field is an `unowned(unsafe)` Optional, a table of swiftc writes for nil what is a value of the type,
     * other than swiftc's own code does: number i stands where i - 1 has to stand. Ours has to agree with that code. */
    var shift: UInt32 = 0
    if s.extra > 0 {
        let p = room(size, 0), q = room(size, 0), r = room(size, 0)
        none.withUnsafeBytes { r.copyMemory(from: $0.baseAddress!, byteCount: min(size, none.count)) }
        s.f(7, Store.self)(p, 1, 1, meta)
        o.f(7, Store.self)(q, 1, 1, meta)
        if hex(p, size) != hex(q, size) { shift = 1 }
        same("nil around, by swiftc's table", 1 + shift, s.f(6, Get.self)(r, 1, meta))
        same("nil around", 1, o.f(6, Get.self)(r, 1, meta))
        for x in [p, q, r] { x.deallocate() }
    }
    autoreleasepool {
        let values = make()
        func text(_ p: Raw) -> String { "\(p.assumingMemoryBound(to: T.self).pointee)" }
        values.withUnsafeBufferPointer { b in
            let base = UnsafeMutableRawPointer(mutating: UnsafeRawPointer(b.baseAddress!)), stride = MemoryLayout<T>.stride
            for i in values.indices {
                let v = base + i * stride, want = text(v)
                // copy, twice, and end of one
                let x = room(size), y = room(size)
                doing = ("copy", i)
                same("copy returns", x, o.f(2, Three.self)(x, v, meta))
                same("copy", want, text(x))
                if takable { same("bytes of a copy", hex(v, size), hex(x, size)) }
                doing = ("take", i)
                same("take returns", y, o.f(4, Three.self)(y, x, meta))
                same("take", want, text(y))
                doing = ("copy again", i)
                _ = o.f(2, Three.self)(x, y, meta)
                doing = ("end", i)
                o.f(1, End.self)(y, meta)
                same("copy of a moved value", want, text(x))
                same("nothing written behind", "a5a5", hex(x + size, 2))
                for j in values.indices {       // assignment over every other value
                    let w = base + j * stride
                    doing = ("copy before assign", i)
                _ = o.f(2, Three.self)(y, w, meta)
                    doing = ("assign", i)
                same("assign returns", y, o.f(3, Three.self)(y, v, meta))
                    same("assign copy \(i) over \(j)", want, text(y))
                    doing = ("assign to itself", i)
                _ = o.f(3, Three.self)(y, y, meta)
                    same("assign to itself", want, text(y))
                    let z = room(size)
                    _ = o.f(2, Three.self)(z, w, meta)
                    doing = ("assign take", i)
                same("assign take returns", y, o.f(5, Three.self)(y, z, meta))
                    same("assign take \(j) over \(i)", text(w), text(y))
                    o.f(1, End.self)(y, meta)
                    z.deallocate()
                }
                // a buffer, as `Any` has it
                doing = ("buffer", i)
                let buffer = room(32), other = room(32)
                if s.flags & 0x20000 == 0 {
                    _ = o.f(2, Three.self)(buffer, v, meta)
                    let at = o.f(0, Three.self)(other, buffer, meta)
                    same("buffer address", other, at)
                    same("buffer", want, text(at))
                    o.f(1, End.self)(other, meta)
                    o.f(1, End.self)(buffer, meta)
                } else {
                    var any: Any = v.assumingMemoryBound(to: T.self).pointee
                    withUnsafeMutablePointer(to: &any) {
                        let at = o.f(0, Three.self)(other, Raw($0), meta)
                        same("box address", s.f(0, Three.self)(buffer, Raw($0), meta), at)
                        same("box", want, text(at))
                        release(other.load(as: UnsafeRawPointer.self))
                        release(other.load(as: UnsafeRawPointer.self))
                    }
                }
                buffer.deallocate()
                other.deallocate()
                // which case, for the enum itself and one around it
                doing = ("number", i)
                for n in [0, 1, 2, s.extra, s.extra &+ 1, s.extra &+ 300, s.extra &+ 70000] where n < 0x80000000 {
                    memset(y, 0, size + 4)
                    memcpy(y, x, size)
                    same("number in an enum around, \(n)", shift == 0 ? s.f(6, Get.self)(y, n, meta) : 0, o.f(6, Get.self)(y, n, meta))
                }
                if isEnum {
                    doing = ("case", i)
                let tag = s.f(11, Tag.self)(x, meta)
                    same("case", tag, o.f(11, Tag.self)(x, meta))
                    let p = room(size), q = room(size)
                    memcpy(p, x, size)
                    memcpy(q, x, size)
                    s.f(12, Project.self)(p, meta)
                    o.f(12, Project.self)(q, meta)
                    same("payload", hex(p, size), hex(q, size))
                    s.f(13, Inject.self)(p, tag, meta)
                    o.f(13, Inject.self)(q, tag, meta)
                    same("case put back", hex(p, size + 2), hex(q, size + 2))
                    same("case read again", tag, o.f(11, Tag.self)(q, meta))
                    p.deallocate()
                    q.deallocate()
                }
                doing = ("last end", i)
                o.f(1, End.self)(x, meta)
                x.deallocate()
                y.deallocate()
            }
        }
        // numbers that no value has
        let e = s.extra
        doing = ("extra values", 0)
        for fill in [UInt8(0), 0xFF, 0x5A] {
            for n in [1, 2, 3, 7, 200, 256, 257, 300, 70000, e, e &+ 1, e &+ 2, e &+ 255, e &+ 256, e &+ 257, e &+ 70000] where n < 0x80000000 {
                for i in [0, 1, 2, 3, 5, 199, 255, 256, 257, e &- 1, e, e &+ 1, e &+ 2, e &+ 256, e &+ 66000, n &- 1, n] where i <= n {
                    let p = room(size, fill), q = room(size, fill)
                    let moved = i > 0 && i <= e ? shift : 0       /* the last one has no number in such a table */
                    s.f(7, Store.self)(p, moved > 0 && i < e ? i + moved : i, max(n, moved > 0 && i < e ? i + moved : n), meta)
                    o.f(7, Store.self)(q, i, n, meta)
                    if moved == 0 || (i < e && (n > e) == (max(n, i + moved) > e)) {
                        same("extra value \(i) of \(n) over \(fill)", hex(p, size + 5), hex(q, size + 5))
                    }
                    if i > 0 { same("extra value \(i) of \(n) read", moved > 0 ? i : s.f(6, Get.self)(p, n, meta), o.f(6, Get.self)(q, n, meta)) }
                    p.deallocate()
                    q.deallocate()
                }
            }
            if isEnum {
                let cases = UInt32(ourCases[name] ?? 0)
                for i in 0..<cases {
                    let p = room(size, fill), q = room(size, fill)
                    s.f(13, Inject.self)(p, i, meta)
                    o.f(13, Inject.self)(q, i, meta)
                    same("case \(i) over \(fill)", hex(p, size + 2), hex(q, size + 2))
                    if fill == 0 { same("case \(i) read", s.f(11, Tag.self)(p, meta), o.f(11, Tag.self)(p, meta)) }
                    p.deallocate()
                    q.deallocate()
                }
            }
        }
    }
    same("objects left", before, live)
}

func finish() -> Never {
    print("values: \(checks) checks, \(failures) failures")
    exit(failures == 0 ? 0 : 1)
}

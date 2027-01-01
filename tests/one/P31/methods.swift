import Far

open class Root {
    var stored: Int64
    public init(_ n: Int64) { stored = n }
    open func go(_ k: Int64) async -> Int64 { await Task.yield(); return stored &* 5 &+ k }
    open var p: Int64 { get { stored } set { stored = newValue &+ 2 } }
}
public protocol Step {
    func go(_ k: Int64) async -> Int64
    var p: Int64 { get set }
}

final class NearChild: Root {
    override func go(_ k: Int64) async -> Int64 { let n = await super.go(k); await Task.yield(); return ~n }
    override var p: Int64 { get { super.p &* 2 } set { super.p = newValue ^ 5 } }
}
public final class FarChild: Far.Root {
    override public func go(_ k: Int64) async -> Int64 { await Task.yield(); return k &- 9 }
    override public var p: Int64 { get { super.p &* 7 } set { super.p = newValue ^ 9 } }
    func original(_ k: Int64) async -> Int64 { await super.go(k) }
}
struct Wide: Step, Far.Step {
    var a: Int64, b: String, p: Int64
    func go(_ k: Int64) async -> Int64 { await Task.yield(); return a &+ p &* k &+ Int64(b.utf8.count) }
}
final class Held: Step, Far.Step {
    var list: [Int64] = [1]
    func go(_ k: Int64) async -> Int64 { list.append(k); await Task.yield(); return list.reduce(0, &+) }
    var p: Int64 { get { list.last! } set { list.append(newValue) } }
}

@_silgen_name("near_class_go") func nearGo(_ r: Root, _ k: Int64) async -> Int64
@_silgen_name("near_class_add") func nearAdd(_ r: Root, _ k: Int64)
@_silgen_name("near_step_go") func nearGo<T: Step>(_ t: T, _ k: Int64) async -> Int64
@_silgen_name("near_step_add") func nearAdd<T: Step>(_ t: inout T, _ k: Int64)
@_silgen_name("far_class_go") func farGo(_ r: Far.Root, _ k: Int64) async -> Int64
@_silgen_name("far_class_add") func farAdd(_ r: Far.Root, _ k: Int64)
@_silgen_name("far_step_go") func farGo<T: Far.Step>(_ t: T, _ k: Int64) async -> Int64
@_silgen_name("far_step_add") func farAdd<T: Far.Step>(_ t: inout T, _ k: Int64)
@_silgen_name("far_super_go") func farSuper(_ lexical: FarChild, _ r: Far.Root, _ k: Int64) async -> Int64
@_silgen_name("context_go") func contextGo<T: Step>(_ t: T, _ k: Int64, _ context: inout Int8) async -> Int64

nonisolated(unsafe) var seen = 0, bad = 0
func same(_ a: Int64, _ b: Int64, _ what: String) {
    seen += 1
    if a != b { bad += 1; print("FAIL", what, a, b) }
}

func near(_ make: () -> Root, _ k: Int64) async {
    let a = make(), b = make()
    same(await nearGo(a, k), await b.go(k), "near class go")
    nearAdd(a, k); b.p &+= k
    same(a.stored, b.stored, "near class add")
}
func far(_ make: () -> Far.Root, _ k: Int64) async {
    let a = make(), b = make()
    same(await farGo(a, k), await b.go(k), "far class go")
    farAdd(a, k); b.p &+= k
    same(a.p, b.p, "far class add")
}
func steps<T: Step & Far.Step>(_ make: () -> T, _ k: Int64) async {
    var a = make(), b = make()
    same(await nearGo(a, k), await (b as any Step).go(k), "near step go")
    nearAdd(&a, k); b.p &+= k
    same(a.p, b.p, "near step add")
    same(await farGo(a, k), await (b as any Far.Step).go(k), "far step go")
    farAdd(&a, k); b.p &+= k
    same(a.p, b.p, "far step add")
    /* An existential ends with the type and the table, a closure's context has them behind its header of two words. */
    let whole = UnsafeMutablePointer<any Step>.allocate(capacity: 1)
    whole.initialize(to: a)
    let words = UnsafeMutablePointer<UInt>.allocate(capacity: 4)
    whole.withMemoryRebound(to: UInt.self, capacity: 5) { for i in 0..<4 { words[i] = $0[i + 1] } }
    let context = UnsafeMutableRawPointer(words).assumingMemoryBound(to: Int8.self)
    same(await contextGo(a, k, &context.pointee), await b.go(k), "closure context")
    whole.deinitialize(count: 1)
    whole.deallocate()
    words.deallocate()
}

@main enum Main {
    static func main() async {
        for k: Int64 in [0, 1, -1, 1 << 40, .max, .min] {
            await near({ Root(4) }, k); await near({ NearChild(6) }, k)
            await far({ Far.Root(8) }, k); await far({ FarChild(10) }, k)
            let c = FarChild(12)
            same(await farSuper(c, c, k), await c.original(k), "far super go")
            await steps({ Wide(a: 3, b: "abc", p: 11) }, k); await steps({ Held() }, k)
        }
        print(bad == 0 ? "methods: \(seen) checks" : "methods: \(bad) of \(seen) checks failed")
    }
}

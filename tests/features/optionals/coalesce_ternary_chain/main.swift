protocol Sources {
    var isMockWorld: Bool { get }
    var wholeWorld: Whole? { get }
}
struct Whole: Sources {
    var isMockWorld: Bool { false }
    var wholeWorld: Whole? { self }
}
struct Claim { let name: String }
struct Memo { var count = 0 }
func pub(_ x: Int, in w: Whole, _ m: inout Memo) -> Claim? { m.count += 1; return nil }
func c1(_ x: Int, in w: some Sources) -> Claim? { nil }
func c2(_ x: Int, in w: some Sources) -> Claim? { nil }
func c3(_ x: Int, in w: some Sources) -> Claim? { nil }
func c4(_ x: Int, in w: some Sources) -> Claim? { nil }
func c5(_ x: Int, in w: some Sources) -> Claim? { nil }
func c6(_ x: Int, in w: some Sources, _ m: inout Memo) -> Claim? { m.count += 1; return nil }
func c7(_ x: Int, in w: some Sources) -> Claim? { nil }
func c8(_ x: Int, in w: some Sources) -> Claim? { nil }
func c9(_ x: Int, in w: some Sources) -> Claim? { nil }
func c10(_ x: Int, in w: some Sources) -> Claim? { nil }
func c11(_ x: Int, in w: some Sources) -> Claim? { nil }
func c12(_ x: Int, in w: some Sources) -> Claim? { nil }
func c13(_ x: Int, in w: some Sources) -> Claim? { nil }
func c14(_ x: Int, in w: some Sources) -> Claim? { nil }
func test(_ x: Int, in world: some Sources, _ memo: inout Memo) -> Claim? {
    guard !world.isMockWorld, let world = world.wholeWorld else {
        return world.wholeWorld.flatMap { pub(x, in: $0, &memo) }.map { $0 }
            ?? c1(x, in: world)
            ?? (x > 0 ? c2(x, in: world) : nil)
            ?? c3(x, in: world)
            ?? world.wholeWorld.flatMap { c4(x, in: $0) }
            ?? world.wholeWorld.flatMap { c6(x, in: $0, &memo) }
            ?? c5(x, in: world)
    }
    guard let claim = c1(x, in: world) ?? c2(x, in: world) else {
        let s = c3(x, in: world)
            ?? c6(x, in: world, &memo)
            ?? c4(x, in: world)
        let a = s
            ?? c5(x, in: world)
            ?? c7(x, in: world)
            ?? c8(x, in: world)
            ?? c9(x, in: world)
        return a
            ?? c10(x, in: world)
            ?? c11(x, in: world)
            ?? c12(x, in: world)
            ?? c13(x, in: world)
            ?? c14(x, in: world)
    }
    return claim
}
var m = Memo()
print(test(1, in: Whole(), &m)?.name ?? "none", m.count)

struct Item { let v: Int }
func maybeItem(_ x: Int) -> Item? { x > 2 ? Item(v: x) : nil }
func pick(_ x: Int) -> Item? { (x > 0 ? maybeItem(x) : nil) ?? maybeItem(x + 2) }
print(pick(1)?.v ?? -1, pick(3)?.v ?? -1)

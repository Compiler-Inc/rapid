enum CowErr: Error { case boom }

@inline(never)
func maybeAlias(_ a: inout [Int], out: inout [Int], fail: Bool) throws {
    a.append(4)
    out = a
    if fail { throw CowErr.boom }
}

@inline(never)
func testTryApply(_ fail: Bool) -> Int {
    var a: [Int] = [10, 20]
    a.append(30) // uniquely referenced before try_apply
    var snap: [Int] = []
    do {
        try maybeAlias(&a, out: &snap, fail: fail)
        a[0] = 999 // normal edge: must COW because snap aliases a
    } catch {
        a[0] = 777 // error edge: must COW because snap aliases a
    }
    return a[0] &* 100 &+ snap[0]
}

@inline(never)
func runClosure(_ f: () -> Void) { f() }

@inline(never)
func testStackClosure() -> Int {
    var v = 5
    let bump = { v &+= 7 }
    let before = v
    runClosure(bump)
    let after = v
    return before &* 100 &+ after
}

struct L9 { var x: Int; var y: Int }
struct L8 { var a: L9; var b: Int }
struct L7 { var a: L8; var b: Int }
struct L6 { var a: L7; var b: Int }
struct L5 { var a: L6; var b: Int }
struct L4 { var a: L5; var b: Int }
struct L3 { var a: L4; var b: Int }
struct L2 { var a: L3; var b: Int }
struct L1 { var a: L2; var b: Int }
struct L0 { var a: L1; var b: Int }

@inline(never)
func writeDeep(_ r: inout L0) -> Int {
    r.a.a.a.a.a.a.a.a.a.x = 11
    let before = r.a.a.a.a.a.a.a.a.a.x
    r.a.a.a.a.a.a.a.a.a.x = 42
    let after = r.a.a.a.a.a.a.a.a.a.x
    return before &+ after
}

@inline(never)
func testDeepStruct() -> Int {
    var r = L0(a: L1(a: L2(a: L3(a: L4(a: L5(a: L6(a: L7(a: L8(a: L9(x: 1, y: 2), b: 0), b: 0), b: 0), b: 0), b: 0), b: 0), b: 0), b: 0), b: 0)
    return writeDeep(&r)
}

@inline(never)
func isEvenMR(_ n: Int) -> Bool {
    if n == 0 { return true }
    return isOddMR(n &- 1)
}

@inline(never)
func isOddMR(_ n: Int) -> Bool {
    if n == 0 { return false }
    return isEvenMR(n &- 1)
}

@inline(never)
func testMutualRec(_ flag: Bool, _ n: Int) -> Int {
    if !flag { return 0 }
    return (isEvenMR(n) ? 1 : 0) &+ (isOddMR(n &+ 1) ? 1 : 0)
}

print(testTryApply(false))
print(testTryApply(true))
print(testStackClosure())
print(testDeepStruct())
print(testMutualRec(true, 6))
print(testMutualRec(false, -1))

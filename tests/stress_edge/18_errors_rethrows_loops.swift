enum ParseErr: Error {
    case empty
    case negative(Int)
    case overflow
}

@inline(never)
func check(_ x: Int) throws -> Int {
    if x == 0 { throw ParseErr.empty }
    if x < 0 { throw ParseErr.negative(x) }
    if x > 100 { throw ParseErr.overflow }
    return x * 2
}

@inline(never)
func applyRethrow<T>(_ x: T, _ f: (T) throws -> T) rethrows -> T {
    return try f(x)
}

var sum = 0
var errs = 0
for v in [-3, 0, 5, 10, 200, -1, 7] {
    do {
        sum += try check(v)
    } catch ParseErr.empty {
        errs += 1
    } catch ParseErr.negative(let n) {
        errs += 10 - n
    } catch {
        errs += 100
    }
}
print("loop:\(sum),\(errs)")

let optOk = try? check(8)
let optFail = try? check(-2)
let mustOk = try! check(9)
print("opts:\(optOk ?? -1),\(optFail ?? -1),\(mustOk)")

let rt1 = applyRethrow(12) { $0 + 5 }
var rt2 = -1
do {
    rt2 = try applyRethrow(-5) { try check($0) }
} catch {
    rt2 = -99
}
print("rt:\(rt1),\(rt2)")

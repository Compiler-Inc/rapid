// Typed throws with generics, closures, defer LIFO order, try?/try!
enum MyErr: Error, Equatable {
    case empty
    case neg(Int)
}

func checkedSum<E: Error>(_ xs: [Int], onNeg: (Int) -> E) throws(E) -> Int {
    var log: [String] = []
    defer { log.append("d1") }
    var acc = 0
    for x in xs {
        defer { log.append("i\(x)") }
        if x < 0 {
            throw onNeg(x)
        }
        acc += x
    }
    return acc
}

var trace: [String] = []
func runTyped(_ xs: [Int]) throws(MyErr) -> Int {
    defer { trace.append("outer") }
    if xs.isEmpty {
        defer { trace.append("empty-defer") }
        throw .empty
    }
    defer { trace.append("after-check") }
    var s = 0
    for x in xs {
        defer { trace.append("step-\(x)") }
        if x < 0 { throw .neg(x) }
        s += x
    }
    return s
}

func callGeneric<T, E: Error>(_ body: () throws(E) -> T) -> Result<T, E> {
    do {
        return .success(try body())
    } catch {
        return .failure(error)
    }
}

let r1 = callGeneric { try runTyped([]) }
let r2 = callGeneric { try runTyped([3, -2, 5]) }
let r3 = callGeneric { try runTyped([1, 2, 3]) }
print("\(r1) | \(r2) | \(r3)")
print(trace.joined(separator: ","))
let opt: Int? = try? runTyped([1, -9])
print("opt=\(String(describing: opt))")
let forced: Int = try! runTyped([10, 20])
print("forced=\(forced)")
let r4 = callGeneric { try checkedSum([4, -5]) { MyErr.neg($0) } }
print("r4=\(r4)")

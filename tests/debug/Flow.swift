func seven() -> Int {
    7
}
struct S {
    var a: Int = seven()
    var b = [seven(),
             seven()]
    let c = 5
}
final class K {
    let s = S()
    var n = seven()
    init(x: Int) {
        n = x
    }
}
func dflt(_ a: Int = seven(), b: Int = 3) -> Int { a + b }
let g: Int = seven()
func pick(_ n: Int) -> Int {
    switch n + seven() {
    case 1:
        return seven()
    case seven():
        return 2
    case let k where k > seven():
        let z = k + 1
        return z
    default:
        break
    }
    let r = if n > 3 {
        seven()
    } else {
        n + 1
    }
    let q = switch r {
    case 2: seven()
    default: 9
    }
    return q
}
func bad(_ n: Int) -> Int {
    do {
        if n > 1 {
            throw CancellationError()
        }
        try thrower(n)
    } catch let e as CancellationError {
        _ = e
        return seven()
    } catch {
        print(error)
    }
    return dflt()
}
func thrower(_ n: Int) throws {}
func flt(_ x: Double) -> Double {
    let y = x * 2.5
    let t = true
    return t ? y : 1
}
func text(_ n: Int) -> String {
    let s = "a \(n) b \(seven())"
    return s
}

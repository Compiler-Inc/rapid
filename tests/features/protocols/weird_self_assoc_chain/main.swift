// Multi-level associated type chain + recursive constraint + witness forwarding
protocol P1 {
    associatedtype A: P2 where A.B == Self
    func step() -> A
    var score: Int { get }
}
protocol P2 {
    associatedtype B: P1 where B.A == Self
    func back() -> B
    var weight: Int { get }
}

struct Alpha: P1 {
    let n: Int
    func step() -> Beta { Beta(m: n + 10) }
    var score: Int { n }
}
struct Beta: P2 {
    let m: Int
    func back() -> Alpha { Alpha(n: m * 2) }
    var weight: Int { m }
}

func bounce<T: P1>(_ x: T, times: Int) -> Int {
    var cur = x
    for _ in 0..<times {
        let mid = cur.step()
        cur = mid.back()
    }
    return cur.score + cur.step().weight
}

func bounceExist(_ x: any P1) -> Int {
    func go<T: P1>(_ v: T) -> Int { bounce(v, times: 3) }
    return go(x)
}

print(bounce(Alpha(n: 1), times: 4), bounceExist(Alpha(n: 2)))

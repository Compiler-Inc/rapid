struct Box<T> {
    var v: T
    static func make(_ x: T) -> Box<T> { Box(v: x) }
}

struct Outer<T> {
    struct Inner<U> {
        var t: T
        var u: U
    }
}

typealias MyBox<T> = Box<T>

struct Holder {
    let items: Array<_> = [10, 20]
}

let topOpt: _? = 42
let topTuple: (_, Int) = ("top", 6)
let topFn: @Sendable (_) -> Int = { (x: Int) in x * 2 }

func takeMeta<T>(_ t: Box<T>.Type) -> T.Type { T.self }
func applyArr<T>(_ x: T, _ f: (T) -> [T]) -> [T] { f(x) }
func applyOpt<T, U>(_ x: T, _ f: (T) -> U) -> U { f(x) }
func runInout(_ f: (inout [Int]) -> Void) -> [Int] {
    var xs = [1]
    f(&xs)
    return xs
}

func noneInt() -> Int? { Optional<_>.none }
func okResult() -> Result<Int, any Error> { Result<_, any Error>.success(10) }
func okArrResult() -> Result<[Int], any Error> { Result<Array<_>, _>.success([11, 12]) }

func checkPlaceholders() {
    let b1 = Box<_>(v: 1)
    let b2 = Box<_>.make(2)
    let b3 = Box<Array<_>>(v: [3, 4])
    let nested = Outer<_>.Inner<_>(t: 5, u: "hi")
    let mb1 = MyBox<_>(v: 6)
    let mb2 = MyBox<_>.make(7)

    let a1 = Array<_>(repeating: 9, count: 3)
    let a2 = [_](repeating: "a", count: 2)
    let d1 = Dictionary<String, _>(uniqueKeysWithValues: [("k", 7)])
    let d2 = [String: _](uniqueKeysWithValues: [("m", 8)])
    let o1 = _?(9)

    let m1: Int.Type = takeMeta(Box<_>.self)
    let m2: [Int].Type = [_].self
    let m3: [String: Int].Type = [String: _].self
    let m4: Int?.Type = _?.self
    let m5: (Int, String).Type = (Int, _).self

    let c1 = [1, 2] as Array<_>
    let c2: [Double] = [1, 2] as [_]
    let anyBox: Any = Box(v: 99)
    let c3: Box<Int>? = anyBox as? Box<_>
    let c4: Box<Int> = anyBox as! Box<_>
    let anyArr: Any = [4, 5]
    let c5: [Int]? = anyArr as? [_]

    let optArr: [Int]? = [1, 2, 3]
    var ifSum = 0
    if let xs: Array<_> = optArr { ifSum += xs.count }
    let optInt: Int? = 5
    if let y: _ = optInt { ifSum += y }
    func guardCheck(_ a: [Int]?) -> Int {
        guard let z: [_] = a else { return 0 }
        return z.count
    }
    ifSum += guardCheck(optArr)

    var loopSum = 0
    let rows = [[1, 2], [3]]
    for row: Array<_> in rows { loopSum += row.count }
    let nums = [10, 20]
    for n: _ in nums { loopSum += n }
    let pairs = [("a", 4), ("b", 5)]
    for (_, v): (_, Int) in pairs { loopSum += v }

    let fn1: (_) -> Int = { (x: Int) in x + 1 }
    let fn2: (Int) -> _ = { $0 + 2 }
    let fn3: (_) -> _ = { (x: Int) in "\(x)" }
    let cl1: ([Int]) -> Int = { (xs: Array<_>) in xs.count }
    let cl2: (Int) -> Int = { (x: _) in x * 3 }
    let cl3: (Int) -> [Int] = { (x: Int) -> Array<_> in [x, x] }
    let cl4 = { (x: Int) -> Array<_> in [x + 1] }
    let cl5 = applyArr(4) { (x: _) -> Array<_> in [x] }
    let cl6: Int? = applyOpt(5) { (x: _) -> _? in x }
    let cl7 = runInout { (xs: inout Array<_>) in xs.append(2) }

    var raw = 77
    let ptrVal = withUnsafeMutablePointer(to: &raw) { p -> Int in
        let q = UnsafePointer<_>(p)
        return q.pointee
    }

    let ok1 = (try? okResult().get()) ?? 0
    let ok2 = (try? okArrResult().get().count) ?? 0
    let h = Holder()

    print(b1.v, b2.v, b3.v.count, nested.t, nested.u, mb1.v, mb2.v)
    print(a1.count, a2.count, d1["k"]!, d2["m"]!, o1!, noneInt() == nil, ok1, ok2)
    print(m1, m2, m3, m4, m5)
    print(c1.count, c2[0], c3?.v ?? 0, c4.v, c5?.count ?? 0)
    print(ifSum, loopSum, fn1(3), fn2(3), fn3(3), cl1([1, 2]), cl2(4), cl3(1).count, cl4(2)[0], cl5[0], cl6!, cl7.count)
    print(ptrVal, topOpt!, topTuple.0, topTuple.1, topFn(5), h.items.count)
}

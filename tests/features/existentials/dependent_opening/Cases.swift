protocol Tag<A> {
    associatedtype A
    var value: A { get }
}

struct IntTag: Tag {
    var value: Int
}

struct SeqTag: Tag {
    var value: [Int]
}

protocol Marker {
    var mark: Int { get }
}

struct MarkBox: Marker {
    var mark: Int
}

struct Accumulator<X> {
    func countMatching<S: Sequence>(_ s: S, _ eq: (X, S.Element) -> Bool, target: X) -> Int where S.Element == X {
        var n = 0
        for item in s where eq(target, item) { n += 1 }
        return n
    }
}

func appendGeneric<E>(_ dst: inout [E], _ xs: any Collection<E>) {
    dst.append(contentsOf: xs)
}

func sumMatching<S: Sequence, T: Collection>(_ a: S, _ b: T) -> Int where S.Element == T.Element {
    var total = 0
    for _ in a { total += 1 }
    for _ in b { total += 1 }
    return total
}

func pairSame<T: Tag, U>(_ t: T, _ u: U) -> U where T.A == U {
    _ = t
    return u
}

func pickFirst<S: Sequence, T>(_ s: S, fallback: T) -> T where S.Element == T {
    var it = s.makeIterator()
    return it.next() ?? fallback
}

func checkChained<T: Tag, U: Sequence>(_ t: T, _ u: U) -> Int where T.A: Sequence, T.A.Element == U.Element {
    _ = t
    var n = 0
    for _ in u { n += 1 }
    return n
}

func metaSame<S: Sequence, T: Sequence>(_ a: S.Type, _ b: T.Type) -> Int where S.Element == T.Element {
    _ = (a, b)
    return 1
}

func appendMarkers(_ dst: inout [any Marker], _ src: any Collection<any Marker>) {
    dst.append(contentsOf: src)
}

func runDependentOpening() {
    var nums = [1]
    let col: any Collection<Int> = [2, 3]
    let seq: any Sequence<Int> = [4, 5]
    nums.append(contentsOf: col)
    nums.append(contentsOf: seq)
    let extraCol: any Collection<Int> = [6]
    appendGeneric(&nums, extraCol)

    let m = sumMatching(seq, col)
    let matched = Accumulator<Int>().countMatching(seq, ==, target: 4)
    let tag: any Tag<Int> = IntTag(value: 7)
    let paired = pairSame(tag, 8)
    let first = pickFirst(seq, fallback: 0)
    let stag: any Tag<[Int]> = SeqTag(value: [1, 2])
    let chained = checkChained(stag, col)
    let m1: any Sequence<Int>.Type = [Int].self
    let m2: any Sequence<Int>.Type = Set<Int>.self
    let meta = metaSame(m1, m2)

    var markers: [any Marker] = [MarkBox(mark: 1)]
    let extraMarkers: any Collection<any Marker> = [MarkBox(mark: 2), MarkBox(mark: 3)]
    appendMarkers(&markers, extraMarkers)

    print(nums.reduce(0, +), m, matched, paired, first, chained, meta, markers.count)
}

struct Wrap<T> { var x: T }
struct Item { var n: Int }
protocol Valued { var n: Int { get } }
extension Item: Valued {}

extension Array where Self.Element == Int {
    func sumSelfInt() -> Int { reduce(0, +) }
}

extension Array where Self.Element == Item {
    func sumSelfItem() -> Int { map(\.n).reduce(0, +) }
}

extension Array where Self.Element: Valued {
    func sumSelfProto() -> Int { map(\.n).reduce(0, +) }
}

extension Array where Self.Element == Wrap<Int> {
    func sumSelfWrap() -> Int { map(\.x).reduce(0, +) }
}

extension Array where Self.Element == Int? {
    func sumSelfOpt() -> Int { compactMap { $0 }.reduce(0, +) }
}

extension Collection where Self.Element == Int {
    func sumCollSelfInt() -> Int { reduce(0, +) }
}

struct MyArr<T> {
    typealias Element = T
    var v: T
}

extension MyArr where Self.Element == Int {
    func getSelfInt() -> Int { v }
}

func run() {
    let ints = [1, 2, 3, 4]
    let items = [Item(n: 10), Item(n: 20)]
    let wraps = [Wrap(x: 5), Wrap(x: 7)]
    let opts: [Int?] = [2, nil, 8]
    print(ints.sumSelfInt())
    print(items.sumSelfItem())
    print(items.sumSelfProto())
    print(wraps.sumSelfWrap())
    print(opts.sumSelfOpt())
    print(ints.sumCollSelfInt())
    print(MyArr(v: 42).getSelfInt())
}

run()

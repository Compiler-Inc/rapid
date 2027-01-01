// The members of the value in a box of type `any P`: a member type of P is its bound in a box.
protocol Extra { func extra() }
protocol Inner { associatedtype B; var b: B { get } }
protocol Sub {
    associatedtype A: Extra & Inner
    associatedtype N
    associatedtype F: Collection where F.Element == Int
    associatedtype L where L == [A]
    var a: A { get }
    var n: N { get }
    var f: F { get }
    var l: L { get }
    var pair: (A, N) { get }
    var fn: () -> A { get }
    var named: [String: A] { get }
    var me: Self { get }
    func own() -> [Self]
    func maybe() -> A?
    func each(_ f: (A) -> Void)
    func take(_ x: A)
    func take(_ x: Int) -> Bool
    subscript(_ i: Int) -> A { get }
}
protocol Store<Item> {
    associatedtype Item
    associatedtype Key: Hashable
    func put(_ x: Item) -> Int
    func get(_ k: Key) -> Item?
    var all: [Item] { get }
}
protocol Named { var name: String { get } }
protocol AnyStore: Store where Item == Any, Key == Int {}
protocol Child: Store, Named where Key == String {}
func some<T>() -> T { fatalError() }

let s: any Sub = some(), store: any Store = some(), ints: any Store<Int> = some(), child: any Child = some()
let anys: any AnyStore = some(), names: any Store<any Named> = some(), name: any Named = some()
let both: any Store<Int> & Named = some(), values: any RandomAccessCollection<Int> = some(), list: any Collection = some()

let a = s.a
let b = s.a.b
let n = s.n
let first = s.f.first
let l = s.l
let pair = s.pair
let fn = s.fn
let named = s.named
let me = s.me
let own = s.own()
let maybe = s.maybe()
let taken = s.take(1)
let indexed = s[0]
let all = store.all
let mapped = store.all.map { $0 }
let int = ints.put(1) + ints.all[0]
let found = child.get("a")
let any = anys.put("a")
let got = anys.get(1)
let put = names.put(name)
let text = names.all.first?.name
let sum = both.put(1) + both.all[0]
let last = values.last
let prefix = values.prefix(2).first
let count = list.count
let start = list.startIndex

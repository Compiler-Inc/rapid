protocol Inner { func inner() -> Int }
protocol Extra { func extra() -> Int }
protocol Outer { associatedtype A: Inner; var a: A { get }; func take(_ a: A) -> A }
protocol Sub: Outer where A: Extra {}
protocol Holder { associatedtype Items: Collection where Items.Element: Inner; var items: Items { get } }
struct One: Inner, Extra { func inner() -> Int { 1 }; func extra() -> Int { 1 } }
struct Out: Sub { var a = One(); func take(_ a: One) -> One { a } }
struct Shelf: Holder { var items = [One()] }
func out<T>(_ t: T) -> some Sub { Out() }
func shelf() -> some Holder { Shelf() }
func numbers() -> some BidirectionalCollection<Int> { [1] }
func things() -> some BidirectionalCollection { [1] }
func two<T: Hashable>(_ t: T) -> (some Inner, some Extra) { (One(), One()) }

func showExtra<T: Extra>(_ t: T) -> Int { t.extra() }
func showInner<T: Inner>(_ t: T) -> Int { t.inner() }
func showOuter<T: Outer>(_ t: T) -> Int { t.a.inner() }
func same<T>(_ a: T, _ b: T) -> Bool { true }

let o = out(1)
let member = showExtra(o.a) + showInner(o.a) + showExtra(o.take(o.a)) + showOuter(o)
let equal = same(o.a, o.take(o.a))
let h = shelf()
let read = showInner(h.items.first!) + showInner(h.items[h.items.startIndex])
let mapped = h.items.map { $0.inner() }
let n = numbers()
let number = n[n.startIndex]
let last = n.dropLast().last
let cut = n[n.startIndex...].first
let list = things()
let alike = same(list.first, list.dropLast().last)
let part = showInner(two("a").0) + showExtra(two("a").1)
func loop() -> Int {
    let h = shelf(), n = numbers()
    var sum = 0
    for i in h.items { sum += showInner(i) }
    for i in n { sum += i }
    return sum
}

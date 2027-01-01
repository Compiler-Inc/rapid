typealias Table = Dictionary
typealias Again = Table
struct Box<Item> {
    var item: Item
    typealias Me = Box
    typealias Twin = Pair
    func me() -> Me { self }
    func twin() -> Twin<Item, Int> { Twin(a: item, b: 1) }
}
struct Pair<A, B> { var a: A; var b: B }
extension Pair { typealias Turned = Pair<B, A>; var turned: Turned { Turned(a: b, b: a) } }

protocol Task1 {}
extension Task1 {
    typealias Slot = Holder
    typealias Boxed = Box
}
@propertyWrapper final class Holder<Value> {
    var wrappedValue: Value
    let title: String
    init(wrappedValue: Value, title: String) { self.wrappedValue = wrappedValue; self.title = title }
    init(title: String) where Value: ExpressibleByNilLiteral { wrappedValue = nil; self.title = title }
    var projectedValue: Holder<Value> { self }
}
struct Job: Task1 {
    @Slot(title: "n") var count = 9
    @Slot(title: "s") var name: String?
    @Slot(title: "w") var word = "go"
    var box: Boxed<String> = Boxed(item: "b")
    func show() { count += 1; print(count, name ?? "-", word, $word.title, box.item) }
}
func names() {
    let t: Table<String, Int> = ["a": 1]
    let u: Again<Int, [Int]> = [2: [3]]
    let v: Table = [1.5: true]
    let e = Again<String, Bool>()
    print(t["a"]!, u[2]!, type(of: v), e.isEmpty)
    let b = Box(item: "x")
    print(b.me().item, b.twin(), type(of: b.twin().turned))
}

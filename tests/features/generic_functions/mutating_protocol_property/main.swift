protocol Storable {
    init(_ n: Int)
    var n: Int { get }
    var value: Int { get set }
}
extension Storable {
    var value: Int {
        get { n }
        set { self = Self(newValue) }
    }
}
class Base {}
final class Item: Base, Storable {
    let n: Int
    init(_ n: Int) { self.n = n }
}
class Box<T> where T: Base, T: Storable {
    var item: T!
    func update() { item.value = 42 }
}
let original = Item(3)
let box = Box<Item>()
box.item = original
box.update()
print(original.n, box.item.n)

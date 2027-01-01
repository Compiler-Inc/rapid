protocol Holding {
    associatedtype Object: AnyObject
}
protocol Linked {
    associatedtype Holder: Holding where Holder.Object == Self
}
struct Reference<T: AnyObject> {
    weak var target: T?
}
extension Reference: Holding where T: Linked {
    typealias Object = T
    var value: T { target! }
}
final class Entry: Linked {
    typealias Holder = Reference<Entry>
    let value = 9
}
let entry = Entry()
let holder = Reference(target: entry)
print(holder.value.value)

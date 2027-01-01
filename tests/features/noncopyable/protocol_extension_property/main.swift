public protocol Sized: ~Copyable {
    var length: Int { get }
}

extension Sized where Self: ~Copyable {
    public var doubled: Int? { length * 2 }
}

struct Item: Sized, ~Copyable { let length: Int }
struct Copy: Sized { let length: Int }
func show(_ item: borrowing Item) { print(item.doubled!) }

show(Item(length: 3))
let key = \Copy.doubled
print(Copy(length: 4)[keyPath: key]!)

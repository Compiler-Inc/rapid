protocol Kernel { associatedtype Index: Hashable }
struct Owner: Kernel { typealias Index = Int }
protocol Element: AnyObject {
    associatedtype Parent: Kernel
    associatedtype Key: Hashable where Key == Parent.Index
}

struct Handle {
    let value: any Element
    init<T: Element>(_ value: T) where T.Parent == Owner { self.value = value }
}
extension Element where Parent == Owner {
    var handle: Handle { Handle(self) }
}

final class Cell: Element {
    typealias Parent = Owner
    typealias Key = Int
}

let c = Cell()
print(c.handle.value === c)

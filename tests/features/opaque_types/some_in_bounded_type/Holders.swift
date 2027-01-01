protocol Named { var name: String { get } }
protocol Shelf { associatedtype Item: Named; var items: [Item] { get } }

struct Cat: Named { let name = "cat" }
struct Dog: Named { var name: String }
struct Row<Item: Named>: Shelf { var items: [Item] }

struct Box<Value: Named> { var value: Value }
struct Two<A: Shelf, B: Named> where A.Item == B { var shelf: A; var one: B }
final class Leaf<Value: Named> { var value: Value; init(_ value: Value) { self.value = value } }

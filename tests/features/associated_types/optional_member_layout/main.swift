protocol Participant: AnyObject { var value: Int { get } }
protocol Receiver {
    associatedtype Member: Participant
    var origin: Member { get }
}
struct Box<Item: Participant>: Receiver { let origin: Item }

final class Adapter<A: Participant, B: Participant> {
    var transform: (B) -> A?

    init<T: Receiver>(_ input: T, transform: @escaping (B) -> A? = { $0 as? A }) where T.Member == A {
        self.transform = transform
    }
}

class Node: Participant { var value: Int { 25 } }
final class Child: Node {}

let source = Box(origin: Node())
let adapter = Adapter<Node, Child>(source)
print(adapter.transform(Child())?.value ?? -1)
let empty = Adapter<Node, Child>(source, transform: { _ in nil })
print(empty.transform(Child())?.value ?? -1)

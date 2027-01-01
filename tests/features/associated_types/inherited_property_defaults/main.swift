struct Payload<T> {
    let object: T
    var count: Int
}

protocol Marked {
    associatedtype Owner
    static var payloadType: Payload<Owner>.Type { get set }
    var payload: Payload<Owner> { get set }
    func echo() -> Self
}

extension Marked {
    static var payloadType: Payload<Self>.Type {
        get { Payload<Self>.self }
        set {}
    }

    var payload: Payload<Self> {
        get { Payload(object: self, count: 3) }
        set { print(newValue.count) }
    }

    func echo() -> Self { self }
}

class Parent: Marked {}
final class Child: Parent {}

func check<T: Marked>(_ value: T) -> T.Owner {
    var copy = value
    let first = copy.payload
    copy.payload = Payload(object: first.object, count: 7)
    copy.payload.count += 2
    let type = T.payloadType
    T.payloadType = type
    return first.object
}

func echoed<T: Marked>(_ value: T) -> T {
    value.echo()
}

let child = Child()
let owner: Parent = check(child)
print(owner === child, echoed(child) === child)

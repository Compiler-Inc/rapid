/// Keeps one object of each name.
@MainActor
final class Scope {
    private var objects: [String: AnyObject] = [:]
    private(set) var made = 0

    func object<Object: AnyObject>(_ name: String, _ make: (Scope) -> Object) -> Object {
        if let existing = objects[name] as? Object {
            return existing
        }
        let created = make(self)
        objects[name] = created
        made += 1
        return created
    }
}

enum Loading<Value> {
    case waiting
    case ready(Value, stale: Fault?)
    case broken(Fault)
}

struct Fault: Error, Equatable, Sendable {
    let text: String

    init(_ error: any Error) {
        if let own = error as? Fault {
            self = own
        } else {
            text = "\(type(of: error))"
        }
    }

    init(text: String) {
        self.text = text
    }
}

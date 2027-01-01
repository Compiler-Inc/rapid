protocol IdentityHashable: AnyObject, Hashable {}

extension IdentityHashable {
    func hash(into hasher: inout Hasher) {
        hasher.combine(ObjectIdentifier(self))
    }

    static func == (lhs: Self, rhs: Self) -> Bool {
        ObjectIdentifier(lhs) == ObjectIdentifier(rhs)
    }
}

final class Tag {
    let label: String
    init(_ label: String) { self.label = label }
}

extension Tag: IdentityHashable {}

func run() {
    let a = Tag("alpha")
    let b = Tag("beta")
    print(a == a)
    print(a == b)
    print(a.hashValue == a.hashValue)
    let set: Set<Tag> = [a, a, b]
    print(set.count)
}

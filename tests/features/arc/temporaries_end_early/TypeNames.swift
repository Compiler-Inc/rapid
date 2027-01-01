protocol Named: AnyObject {
    init()
    static var name: String { get }
}

extension Named {
    func twin() -> Self { type(of: self).init() }
}

class Badge: Named {
    required init() {}
    class var name: String { "badge" }
    deinit { print(Self.name, "gone") }
}

final class Medal: Badge {
    override class var name: String { "medal" }
}

func nameTwin<Kind: Named>(_ kind: Kind.Type, _ badge: Badge) {
    print(type(of: badge.twin()).name)
    print("between")
    print(type(of: Kind().twin()).name)
}

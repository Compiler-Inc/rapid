struct Contact: Hashable {
    let id: Int
    var name: String
    var visits: Double

    static func == (left: Contact, right: Contact) -> Bool {
        return left.id == right.id
    }

    func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
}

final class Badge: Hashable {
    let number: Int8
    let holder: Contact
    var scratched = false

    init(number: Int8, holder: Contact) {
        self.number = number
        self.holder = holder
    }

    static func == (left: Badge, right: Badge) -> Bool {
        return left.number == right.number && left.holder == right.holder
    }

    func hash(into hasher: inout Hasher) {
        hasher.combine(number)
        hasher.combine(holder)
    }
}

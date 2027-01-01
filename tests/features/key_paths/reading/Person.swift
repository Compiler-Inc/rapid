struct Address {
    var number: Int16
    var city: String
}

struct Person {
    var active: Bool
    var name: String
    var age: Int
    var home: Address
    var work: Address?
    var scores: [Int]

    var initials: String { String(name.prefix(2)) }
}

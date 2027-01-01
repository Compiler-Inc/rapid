final class Badge {
    let text: String

    init(_ text: String) {
        self.text = text
    }

    deinit {
        print("badge gone:", text)
    }
}

struct Address {
    var street: String
    var number: Int16
}

struct Profile {
    var age: Int?
    var ratio: Double?
    var active: Bool?
    var small: Int8?
    var nickname: String?
    var address: Address?
    var badge: Badge?
    var last: Int = 777
}

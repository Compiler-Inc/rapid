final class Person {
    var name: String
    var age: Int
    var manager: Person?
    var desk: Desk?

    init(name: String, age: Int, manager: Person? = nil) {
        self.name = name
        self.age = age
        self.manager = manager
    }

    func greeting(_ word: String) -> String? {
        return age > 30 ? word + " " + name : nil
    }
}

struct Desk {
    var floor: Int
    var items: [String]
    var lamp: Lamp?

    struct Lamp {
        var watts: Double
    }

    mutating func add(_ item: String) {
        items.append(item)
    }
}

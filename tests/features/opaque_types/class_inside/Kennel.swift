// What is behind `some Dog` or `some AnyObject` is one reference, wherever it is stored.

class Dog {
    var age = 3
    init() {}
    func bark() -> String { "woof \(age)" }
}

final class Puppy: Dog {
    override func bark() -> String { "yip \(age)" }
}

func anyObject() -> some AnyObject { Puppy() }

struct Kennel {
    let dog: some Dog = Puppy()
    weak var visitor: Dog?
}

final class House {
    let owner: some AnyObject = Dog()
    let dog: some Dog = Dog()
    let number: some Equatable = 5
    var pair: (some Dog, Int) { (Puppy(), 2) }
}

func shared() -> String {
    let kennel = Kennel()
    kennel.dog.age = 5
    let same = kennel
    return "\(same.dog.bark()) \(same.dog === kennel.dog)"
}

func list() -> [some Dog] { [Puppy(), Puppy()] }

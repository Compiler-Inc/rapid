import CoreGraphics
import Foundation

final class Puppy: Dog {
    var age = 1
    override func describe(withPrefix prefix: String) -> String { "puppy \(age) " + super.describe(withPrefix: prefix) }
}

func run() {
    let a = Animal(name: "cat")
    a.legs = 3
    print(a.describe(withPrefix: ">"), a.weight, a.isTame)
    a.isTame = true
    print(a.isTame, a.nicknames as Any, Animal(named: "") == nil, Animal(named: "q")!.name)
    a.nicknames = ["x", "y"]
    print(a.nicknames!, a.nicknames?.count ?? 0)
    a.addScore(1.5, forKey: "one")
    a.scores["two"] = 2
    print(a.scores.sorted { $0.key < $1.key }.map { "\($0.key)=\($0.value)" })
    let d = Dog(name: "rex", legs: 4)
    d.friendOf = a
    d.owner = a
    d.bark()
    print(d.describe(withPrefix: "-"), d.friendOf === a, d.owner!.name, d.isTame)
    let p = Puppy(name: "bo", legs: 4)
    p.age = 2
    let seen: Animal = p
    print(seen.describe(withPrefix: "+"), Animal(legs: 6).legs, Dog(legs: 5).name)
    print(a.sum(of: [1, 2, 3]), a.anything(at: 0), a.anything(at: 1) as? String ?? "none")
    print(a.frame(inside: CGRect(x: 0, y: 0, width: 10, height: 10)))
    print(Animal.made)
}

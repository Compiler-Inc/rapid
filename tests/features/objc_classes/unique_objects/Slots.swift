import Foundation

struct Slots {
    var counted = Counted()
    var native = Native()
    var root: NSObject = NSObject()

    mutating func answers() -> [Bool] {
        let first = isKnownUniquelyReferenced(&counted)
        let second = isKnownUniquelyReferenced(&native)
        let third = isKnownUniquelyReferenced(&root)
        return [first, second, third]
    }
}

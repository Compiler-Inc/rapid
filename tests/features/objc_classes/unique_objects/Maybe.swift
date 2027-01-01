import Foundation

struct Maybe {
    var counted: Counted? = Counted()
    var list: NSMutableArray? = NSMutableArray()
    var native: Native? = Native()
    var nothing: Counted?

    mutating func answers() -> [Bool] {
        let first = isKnownUniquelyReferenced(&counted)
        let second = isKnownUniquelyReferenced(&list)
        let third = isKnownUniquelyReferenced(&native)
        let fourth = isKnownUniquelyReferenced(&nothing)
        return [first, second, third, fourth]
    }
}

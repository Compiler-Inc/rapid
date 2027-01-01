protocol Token { var id: Int { get } }
struct SimpleToken: Token { let id: Int }
final class Bag {
    var count = 0
    @discardableResult
    static func += (lhs: Bag, rhs: Token?) -> Token? {
        if rhs != nil { lhs.count += 1 }
        return rhs
    }
}
let bag = Bag()
let t = bag += SimpleToken(id: 3)
print(bag.count, t?.id ?? -1)

class Thing {}
protocol Loose {}
struct Plain: Loose {}
func equal<T: Equatable>(_ x: T) {}
func made(_ f: () -> some Equatable) -> Bool { return f() == f() }
func pairs<C: Collection, R>(_ c: C, _ f: (C.Element) -> R) {}
extension Dictionary { func ask(_ e: Value) { equal(e) } }
func f(_ thing: Thing, _ maybe: Thing?, _ loose: any Loose) {
    let w01: AnyObject = 5
    let w02: AnyObject = maybe
    let w03: AnyObject = loose
    let w04 = 1 === 2
    let w05: Int = type(of: 5)
    let w06: String.Type = type(of: 5)
    pairs([1, 2]) { key, value in 1 }
    let w08: [AnyObject] = [1, 2]
    let w09 = [1, 2].contains("x")
    let w10: Any = made { Plain() }
}

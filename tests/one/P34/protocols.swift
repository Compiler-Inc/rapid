// Descriptors of protocols: kinds of requirements, access, nesting, inherited ones, associated types.
protocol Empty {}
protocol Kinds {
    func f(_ x: Int) -> Int
    func g() throws
    func h() async throws
    static func s()
    mutating func m()
    init()
    init(a: Int) async
    var v: Int { get }
    var w: Int { get set }
    var t: Int { get async throws }
    static var c: Int { get }
    subscript(i: Int) -> Int { get }
    subscript(k k: Int) -> Int { get set }
}
public protocol Open: AnyObject { func a() }
private protocol Hidden { func a() }
fileprivate protocol HiddenToo: Hidden { func b() }
protocol Zeta { func one() }
protocol Alpha: Zeta { func two() }
protocol Both: Zeta, Alpha, Sendable { func both() }
protocol Again: Zeta { func one(); func two() }
protocol Holder<Item> { associatedtype Item; associatedtype Key: Zeta; func get(_ key: Key) -> Item }
protocol Deep: Holder where Item: Holder, Item.Key == Key { associatedtype Other: AnyObject; var other: Other { get } }
protocol Same: Holder where Key == Item { associatedtype Item }
struct Outer { protocol Inside { func a() } }
enum Space { struct Box { protocol Within: Outer.Inside { func b() } } }

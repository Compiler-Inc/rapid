protocol Reads {}
protocol Keyed {
    associatedtype Key
    static var key: Key { get }
}
extension Reads {
    static func read() -> Self.Key where Self: Keyed {
        key
    }
}
struct Item: Reads, Keyed { static var key: Int { 17 } }
print(Item.read())

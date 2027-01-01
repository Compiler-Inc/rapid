// What a cast of an Optional does for targets that say more than one type, and for protocols that Optional itself has.
protocol Named { var name: String { get } }
struct Tag: Named, Equatable { var name = "tag" }
struct Other {}
protocol Holder { associatedtype Item; var item: Item { get } }
struct Box<T>: Holder { var item: T }

func sent(_ x: Tag?) -> String { (x as? any Named & Equatable)?.name ?? "no" }
func isSent(_ x: Tag??) -> Bool { x is any Named & Equatable }
func isSendable(_ x: Int?) -> Bool { (x as Any?) is Int }
func reflectable(_ x: Other?) -> Bool { x is any CustomReflectable }
func described(_ x: Tag?) -> String { x is any CustomDebugStringConvertible ? "described" : "plain" }
func equatable(_ x: Tag?) -> Bool { x is any Equatable }
func notEquatable(_ x: Other?) -> Bool { x is any Equatable }
func encodable(_ x: Int??) -> Bool { x as? any Encodable != nil }
func item<H: Holder>(_ x: Int?, of _: H) -> H.Item? { x as? H.Item }
func isItem<H: Holder>(_ x: Int?, of _: H) -> Bool { x is H.Item }

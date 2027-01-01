// What its author disfavors is still taken where the arguments fit it best before others are looked at.
infix operator <+>
@_disfavoredOverload func plain(_ a: Int) -> String { "Int" }
func plain<T>(_ a: T) -> String { "T" }
@_disfavoredOverload func text(_ a: String) -> String { "String" }
func text<T: StringProtocol>(_ a: T) -> String { "StringProtocol" }
@_disfavoredOverload func whole(_ a: Int) -> String { "Int" }
func whole<T: BinaryInteger>(_ a: T) -> String { "BinaryInteger" }
@_disfavoredOverload func real(_ a: Double) -> String { "Double" }
func real<T>(_ a: T) -> String { "T" }
@_disfavoredOverload func boxed(_ a: Int) -> String { "Int" }
func boxed(_ a: Any) -> String { "Any" }
func list(_ v: [Any]) -> String { "[Any]" }
func list<T>(_ v: T) -> String { "T" }
@_disfavoredOverload func <+> (a: Int, b: Int) -> String { "Int" }
func <+> <T>(a: T, b: T) -> String { "T" }

func run() {
    let v = 2, s = "a", a = [1]
    print(plain(2), plain(v), text("a"), text(s), whole(2), whole(v), real(2.5), real(2), real(true), boxed(2), boxed(v))
    print(list([1]), list(a))
    print(v <+> v, 1 <+> 2)
}

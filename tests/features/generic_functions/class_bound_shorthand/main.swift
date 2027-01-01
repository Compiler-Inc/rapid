protocol P {}
class Base: P {}
enum Mode<T: P> {
    case name(String)
    static func named(_ name: String) -> Mode<T> { .name(name) }
}
final class Holder {
    init<T: Base>(_ x: Mode<T>) { print(T.self) }
    convenience init(_ text: String) { self.init(.named(text)) }
}
_ = Holder("A")

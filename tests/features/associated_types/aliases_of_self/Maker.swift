// `Context` in a type that conforms is that of the type itself, not of any Maker.
struct MakerContext<Of: Maker> {
    var helper: Of.Helper
    var maker: Of
}

protocol Maker {
    associatedtype Helper
    typealias Context = MakerContext<Self>
    typealias Many = [Self]
    func makeHelper() -> Helper
    func make(_ context: Context) -> String
}

extension Maker {
    func made() -> String { make(Context(helper: makeHelper(), maker: self)) }
}

/// Each type names the generic factory that makes it, and the factory says what it makes.
protocol Named { var name: String { get } }
protocol Counted { static var count: Int { get } }
protocol Typed: Named, Counted where Maker.Made == Self {
    associatedtype Maker: Making
    init(number: Int)
}
protocol Making {
    associatedtype Made: Named & Counted
    static func make(_ number: Int) -> Made
}
class Factory<Made: Typed>: Making {
    class func make(_ number: Int) -> Made { Made(number: number) }
}

func describe<T: Named>(_ value: T) -> String { "<\(value.name)>" }
func made<T: Typed>(_ type: T.Type, _ number: Int) -> String {
    let value = T.Maker.make(number)
    return "\(describe(value)) of \(T.count)"
}
func through<Source: Making>(_ maker: Source.Type) -> String { "\(describe(maker.make(7))) \(Source.Made.count)" }

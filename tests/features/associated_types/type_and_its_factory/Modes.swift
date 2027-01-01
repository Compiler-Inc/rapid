struct Mode: Typed {
    typealias Maker = Factory<Mode>
    static let count = 3
    let number: Int
    var name: String { "mode \(number)" }
}
final class Page: Typed {
    typealias Maker = Factory<Page>
    static let count = 12
    let number: Int
    init(number: Int) { self.number = number }
    var name: String { "page \(number * 10)" }
}
func all() -> [String] { [made(Mode.self, 1), made(Page.self, 2), through(Factory<Mode>.self), through(Page.Maker.self)] }

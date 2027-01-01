struct Holder<Element> {
    func consume(_ x: Element, file: String = #file) { print(x) }
}
func make<Element: Codable>(type: Element.Type = Element.self, tag: Int) -> Holder<Element> {
    Holder()
}
class Dispatcher<Element> {
    func run(_ v: Int) {
        make(tag: 0).consume(v)
    }
}
Dispatcher<String>().run(42)

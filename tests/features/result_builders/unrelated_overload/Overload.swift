@resultBuilder
enum Lines {
    static func buildBlock(_ item: Int) -> String { String(item) }
}

protocol Renderable {
    @Lines func render(x: Int) -> String
}

struct Label: Renderable {
    func render(x: Int) -> String { x }
    func render(y: Int) -> String { y }
}

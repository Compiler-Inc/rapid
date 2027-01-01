struct Chain<Value> { var value: Value }

@resultBuilder
enum Chained {
    static func buildPartialBlock<First>(first: Chain<First>) -> Chain<First> { first }
    static func buildPartialBlock<Before, Next>(accumulated: Chain<Before>, next: Chain<Next>) -> Chain<(Before, Next)> {
        Chain(value: (accumulated.value, next.value))
    }
    static func buildExpression<Value>(_ value: Value) -> Chain<Value> { Chain(value: value) }
    static func buildOptional<Value>(_ part: Chain<Value>?) -> Chain<Value?> { Chain(value: part?.value) }
}

func chain<Value>(@Chained _ make: () -> Chain<Value>) -> Value { make().value }

@resultBuilder
struct Gathered<Element> {
    static func buildBlock(_ parts: [Element]...) -> [Element] { parts.flatMap { $0 } }
    static func buildExpression(_ element: Element) -> [Element] { [element] }
    static func buildExpression(_ elements: [Element]) -> [Element] { elements }
    static func buildEither(first: [Element]) -> [Element] { first }
    static func buildEither(second: [Element]) -> [Element] { second }
    static func buildOptional(_ part: [Element]?) -> [Element] { part ?? [] }
}

extension Array {
    init(@Gathered<Element> _ make: () -> [Element]) { self = make() }
}

struct Pages {
    var last: Int?
    @Chained var body: Chain<((String, Int), Int?)> {
        "p"
        1
        if let last { last * 2 }
    }
}

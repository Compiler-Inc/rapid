struct Number: Numbered {
    func number(x: Int) -> Int { x }
    func number(y: Int) -> Int { y }
}

enum Outer: Marked {
    @resultBuilder
    enum Mask {
        static func buildBlock(_ item: Int) -> Int { item + 100 }
    }

    @resultBuilder
    enum discardableResult {
        static func buildBlock(_ item: Int) -> Int { item + 10000 }
    }

    @Mask static func test() -> Int { 5 }
    static func run(@Mask _ make: () -> Int) -> Int { make() }
    static func callTop() -> Int { top { 9 } }
    @discardableResult static func noBuilder() -> Int { 10 }
    static func witness() -> Int { 11 }
}

@Outer.Mask func outside() -> Int { 6 }
@Mask func plain() -> Int { 7 }
func caller() -> Int { accepting { 2 } }
func fromOutside() -> Int { Outer.run { 8 } }

@resultBuilder
enum Empty {
    static func buildBlock() -> Int { 42 }
}

struct Table {
    @Empty subscript(_ row: Int) -> Int { }
    @Empty subscript(column index: Int) -> Int { get { } }
}

struct Shadow: Numbered {
    enum Numbered {}
    func number(x: Int) -> Int { x }
}

struct Extended {
    enum Numbered {}
}

extension Extended: Numbered {
    func number(x: Int) -> Int { x }
}

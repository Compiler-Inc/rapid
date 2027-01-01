// Names that need backticks keep them where the runtime shows them, with spaces that do not break.
public struct `two words` {
    public var `a field` = 1
    var plain = 2
    let `class` = 3
    public init() {}
}

public enum `a+b`: Hashable {
    case `1st`, `one two`, three
    case `with value`(Int), labels(`the first`: Int, second: String)
}

public final class `some class`: `a protocol` {
    var `1` = "one"
    public func `do it`() -> String { "did" }
}

public protocol `a protocol` { func `do it`() -> String }

public struct `box of`<`any thing`> { var `the item`: `any thing` }

public struct Outer { public struct `in side` { var x = 1 } }

func values() -> [Any] {
    [`two words`(), `a+b`.`1st`, `a+b`.`one two`, `a+b`.three, `a+b`.`with value`(4), `a+b`.labels(`the first`: 5, second: "s"),
     `some class`(), `box of`(`the item`: 6), Outer.`in side`()]
}

// The labels of a tuple type that is made at run time.
func pair<T>(_: T.Type) -> Any.Type { (`a b`: T, c: Int).self }
func pairs<T>(_: T.Type) -> Any.Type { (`x-y`: T, `1`: Int, c: Int).self }
func boxed<T>(_ item: T) -> Any { let v: (`a b`: T, c: Int) = (item, 1); return v }

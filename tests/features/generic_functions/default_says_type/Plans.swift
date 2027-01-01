protocol Plan { associatedtype Entry; func first() -> Entry }
struct Often: Plan { let gap: Int; func first() -> Int { gap } }
struct Once: Plan { let word: String; func first() -> String { word } }
extension Plan where Self == Often { static func often(_ gap: Int) -> Often { Often(gap: gap) } }
extension Plan where Self == Once { static func once(_ word: String) -> Once { Once(word: word) } }

/// The bound of the parameter of the type says where `.often` is looked for.
struct Table<P: Plan, Row> {
    let row: Row
    init(_ plan: P, make: (P.Entry) -> Row) { row = make(plan.first()) }
}

func rows() -> [String] {
    let a = Table(.often(4)) { $0 + 1 }
    let b = Table(.once("now")) { $0 + "!" }
    return ["\(a.row)", b.row]
}

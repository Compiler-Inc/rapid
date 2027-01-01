struct P58 { let x: Int = 1; var y = "a"; private var z = 1.5; fileprivate var q: Bool? = nil }
func valuesStructPlain() -> [Any] { [P58()] }
func typesStructPlain() -> [Any.Type] { [P58.self] }

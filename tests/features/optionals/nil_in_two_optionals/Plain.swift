func depth<T>(_ x: T??) -> String {
    switch x {
    case .none: "none"
    case .some(.none): "some none"
    case .some(.some): "value"
    }
}

func a(_ c: Bool, _ i: Int?) -> Int?? { c ? i : .none }
func b(_ c: Bool, _ i: Int?) -> Int?? { c ? i : nil }
func d(_ c: Bool, _ i: Int) -> Int?? { c ? i : nil }
func e(_ c: Bool, _ i: Int) -> Int?? { c ? .some(i) : nil }
func f(_ c: Bool, _ i: Int) -> Int?? { c ? i : .none }
func g(_ c: Bool, _ i: Int??) -> Int?? { c ? i : .none }
func h(_ c: Bool, _ i: Int?) -> Int?? { if c { i } else { nil } }

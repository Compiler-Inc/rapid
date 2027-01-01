func p<T>(_ c: Bool, _ i: T?) -> T?? { c ? i : .none }
func q<T>(_ c: Bool, _ i: T?) -> T?? { c ? i : nil }
func r<T>(_ c: Bool, _ i: T) -> T?? { c ? i : nil }
func s<T>(_ c: Bool, _ i: T) -> T?? { c ? i : .none }
func t(_ c: Bool, _ again: Bool, _ i: Int?) -> Int?? { c ? again ? i : nil : nil }

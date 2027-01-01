struct Un69<T: ~Copyable>: ~Copyable { var v: T }; final class H69 { var f = Un69(v: 1); var o = 2 }
func valuesNcopyGeneric() -> [Any] { [1] }
func typesNcopyGeneric() -> [Any.Type] { [H69.self] }

struct An52<T: AnyObject> { weak var t: T?; var i = 1 }; final class K52 { var a = 1 }
nonisolated(unsafe) let keep52 = K52()
func valuesGenericWeak() -> [Any] { [An52(t: keep52)] }
func typesGenericWeak() -> [Any.Type] { [An52<K52>.self] }

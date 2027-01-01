class GB5<T> { var t: T; var next: GB5<T>?; init(_ t: T) { self.t = t } }; final class GD5<U>: GB5<[U]> { var u: U; init(u: U) { self.u = u; super.init([u]) } }; final class GC5: GB5<String> { var z = 1 }
func valuesGenericClass() -> [Any] { [GB5(1), GD5(u: 2.5), GC5("s")] }
func typesGenericClass() -> [Any.Type] { [GB5<Int>.self, GD5<Bool>.self, GC5.self] }

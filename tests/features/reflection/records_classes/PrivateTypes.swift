private struct Pv12 { fileprivate enum Pe { case z }; let e = Pe.z }; fileprivate final class Pc12<T> { var t: T; init(_ t: T) { self.t = t } }
func valuesPrivateTypes() -> [Any] { [Pv12(), Pc12(1), Pv12.Pe.z] }
func typesPrivateTypes() -> [Any.Type] { [Pv12.self, Pc12<Int>.self, Pv12.Pe.self] }

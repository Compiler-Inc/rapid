struct Box12<T, U> { var t: T; var us: [U]; var f: (T) -> U; var d: [String: T]; var o: T? }
class GB12<T> { var t: T; var next: GB12<T>?; var n: GB12<[T]>?; init(_ t: T) { self.t = t } }
final class GD12<U>: GB12<(U, Int)> { var u: U; init(u: U) { self.u = u; super.init((u, 7)) } }
func show12<T>(_ x: T) { let m = Mirror(reflecting: x); print(T.self, m.subjectType); for c in m.children { print(" ", c.label!, type(of: c.value)) }; if let s = m.superclassMirror { print(s.subjectType, s.children.map { "\($0.label!) \($0.value)" }) } }
func runMirrorGeneric() { show12(Box12<Int, String>(t: 1, us: ["a"], f: { "\($0)" }, d: [:], o: nil)); show12(GB12("a")); show12(GD12(u: 2.5)) }

struct S42: Sendable { var a = 1 }; final class G42<T: Sendable>: Sendable { let t: T; init(_ t: T) { self.t = t } }
struct H42 { var x: any Sendable = 1; var y: any (Sendable & Hashable) = 2 }
func valuesTwoMarker() -> [Any] { [S42(), G42(1), H42()] }
func typesTwoMarker() -> [Any.Type] { [G42<Int>.self, (any Sendable).self, H42.self] }

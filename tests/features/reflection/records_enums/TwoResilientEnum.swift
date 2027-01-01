import Foundation
enum E40 { case a(Date), b(URL), c(Int), d, e }; enum S40 { case u(UUID?), n }
func valuesTwoResilientEnum() -> [Any] { [E40.a(Date(timeIntervalSince1970: 0)), E40.c(1), E40.d, E40.e, S40.n, S40.u(nil)] }
func typesTwoResilientEnum() -> [Any.Type] { [E40.self, S40.self] }

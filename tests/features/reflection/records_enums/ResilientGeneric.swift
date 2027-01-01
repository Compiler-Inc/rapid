import Foundation
struct RG34<T> { var d: Date; var t: T }; enum GE34<T> { case a(Date), b(T), c }
func valuesResilientGeneric() -> [Any] { [RG34(d: Date(timeIntervalSince1970: 0), t: 1), GE34.b("x"), GE34<Int>.c] }
func typesResilientGeneric() -> [Any.Type] { [RG34<Int>.self, GE34<UInt8>.self] }

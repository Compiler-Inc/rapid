import Foundation
class RB20 { var d = Date(timeIntervalSince1970: 1); var i = 1 }; final class RD20: RB20 { var z = "z"; var e: Date? = nil }
func valuesTwoResilientClassSub() -> [Any] { [RD20()] }
func typesTwoResilientClassSub() -> [Any.Type] { [RD20.self] }

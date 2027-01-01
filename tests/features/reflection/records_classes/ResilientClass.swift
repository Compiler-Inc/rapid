import Foundation
final class RC13 { var i = 1; var d = Date(timeIntervalSince1970: 1); var j = "j"; var u: URL? = nil }
func valuesResilientClass() -> [Any] { [RC13()] }
func typesResilientClass() -> [Any.Type] { [RC13.self] }

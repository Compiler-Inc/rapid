import Foundation
struct R55 { var u: URL? = nil; var d = Date(timeIntervalSince1970: 1); var i = 5 }; enum RE55 { case d(Date), n }
func valuesResilientStruct() -> [Any] { [R55(), RE55.d(Date(timeIntervalSince1970: 0)), RE55.n] }
func typesResilientStruct() -> [Any.Type] { [R55.self, RE55.self] }

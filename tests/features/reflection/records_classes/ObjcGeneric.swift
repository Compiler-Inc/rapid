import Foundation
class Ge10<T>: NSObject { var t: T? = nil }; final class Gd10: Ge10<Int> { var z = 1 }
func valuesObjcGeneric() -> [Any] { [1] }
func typesObjcGeneric() -> [Any.Type] { [Ge10<String>.self, Gd10.self] }

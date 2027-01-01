import Foundation
@objc enum OE33: Int { case a, b = 5 }; final class Hold33 { var e = OE33.b; var f: OE33? = nil }
func valuesObjcEnum() -> [Any] { [OE33.b, Hold33()] }
func typesObjcEnum() -> [Any.Type] { [OE33.self] }

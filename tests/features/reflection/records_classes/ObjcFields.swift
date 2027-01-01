import Foundation
struct R9 { var s: NSString = "q"; var o: NSObject? = nil; var a: NSArray? = nil }
func valuesObjcFields() -> [Any] { [R9()] }
func typesObjcFields() -> [Any.Type] { [R9.self, NSString.self] }

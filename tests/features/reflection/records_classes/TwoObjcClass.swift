import Foundation
class V16: NSObject { var a = 1; @objc var b = "b" }
func valuesTwoObjcClass() -> [Any] { [] }
func typesTwoObjcClass() -> [Any.Type] { [V16.self] }

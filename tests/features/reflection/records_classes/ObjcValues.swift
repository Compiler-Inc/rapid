import Foundation
class V11: NSObject { var a = 1; @objc var b = "b"; override var description: String { "V11!" } }; final class W11: V11 { var d = [1]; override var debugDescription: String { "Wd" } }
func valuesObjcValues() -> [Any] { [W11()] }
func typesObjcValues() -> [Any.Type] { [W11.self] }

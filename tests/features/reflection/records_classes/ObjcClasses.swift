import Foundation
class V8: NSObject { var a = 1; @objc var b = "b"; @objc dynamic var c = 2.5 }; final class W8: V8 { var d = [1] }; @objc(Renamed) final class Rn8: NSObject { var r = 1 }; enum Sp8 { final class In: NSObject {} }
func valuesObjcClasses() -> [Any] { [W8().d, Rn8().r] }
func typesObjcClasses() -> [Any.Type] { [V8.self, W8.self, Rn8.self, Sp8.In.self] }

final class A4 { var a = 1 }; final class R4 { weak var w: A4?; unowned(unsafe) var u: A4; unowned var n: A4; init(_ x: A4) { u = x; n = x; w = x } }
nonisolated(unsafe) let keep4 = A4()
func valuesClassRefs() -> [Any] { [R4(keep4)] }
func typesClassRefs() -> [Any.Type] { [R4.self] }

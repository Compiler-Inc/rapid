final class A59 { var a = 1 }; struct R59 { weak var w: A59?; unowned(unsafe) var u: A59; unowned var n: A59; unowned var o: A59? }
nonisolated(unsafe) let keep59 = A59()
func valuesStructRefs() -> [Any] { [R59(w: keep59, u: keep59, n: keep59, o: nil)] }
func typesStructRefs() -> [Any.Type] { [R59.self] }

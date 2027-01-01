protocol R81 {}; class Cl81: R81 {}; struct S81: R81 { var a = 1 }
struct H81 { var r: any R81 = S81(); var a: Any = 1; var o: AnyObject? = nil; var e: (any Error)? = nil; var m: any R81.Type = S81.self; var t: Any.Type = Int.self; var q: S81.Type = S81.self }
func valuesTwoExistPlain() -> [Any] { [H81()] }
func typesTwoExistPlain() -> [Any.Type] { [(any R81).self, Any.self, (any Error).self, H81.self] }

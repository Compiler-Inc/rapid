protocol Q73 { associatedtype A }; protocol R73 {}; protocol RO73: AnyObject {}; class Cl73: R73 {}; struct S73: R73 { var a = 1 }
struct H73 { var r: any R73 = S73(); var a: Any = 1; var o: AnyObject? = nil; var e: (any Error)? = nil; var m: any R73.Type = S73.self; var t: Any.Type = Int.self; var c: Cl73 & R73 = Cl73(); var q: S73.Type = S73.self }
func valuesExistentials() -> [Any] { [H73()] }
func typesExistentials() -> [Any.Type] { [(any R73).self, (any Q73).self, (any R73 & Sendable).self, (R73 & AnyObject).self, (Cl73 & R73).self, Any.self, AnyObject.self, (any Error).self, (any RO73).self, H73.self] }

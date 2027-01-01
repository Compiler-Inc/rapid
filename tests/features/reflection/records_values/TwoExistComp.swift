protocol R80 {}; class Cl80: R80 {}; protocol RO80: AnyObject {}; protocol Q80 { associatedtype A }
struct H80 { var c: (Cl80 & R80)? = nil; var x: (any R80 & RO80)? = nil }
func valuesTwoExistComp() -> [Any] { [H80()] }
func typesTwoExistComp() -> [Any.Type] { [(any Q80).self, (any R80 & Sendable).self, (R80 & AnyObject).self, (Cl80 & R80).self, (any RO80).self] }

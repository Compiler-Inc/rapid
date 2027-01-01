struct E56 {}; struct F56 { var e = E56(); var v: Void = (); var i: Int8 = 3; var f = E56() }
func valuesStructEmpty() -> [Any] { [E56(), F56()] }
func typesStructEmpty() -> [Any.Type] { [E56.self, F56.self] }

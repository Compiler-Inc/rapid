struct A { struct B {}; class C {}; enum G<T> { case x(T) } }
protocol P {}
func runTypebyname() {
  for s in ["1M1AV", "1M1AV1BV", "1M1AV1CC", "1M1AV1GOy_SiG", "1M1P_p", "Si", "SaySiG", "Say1M1AVG", "SiSg", "Si_SSt", "1M4NopeV", "x"] { print(s, _typeByName(s).map { String(reflecting: $0) } ?? "nil") }
  print(_typeName(A.B.self), _typeName(A.B.self, qualified: false), _mangledTypeName(A.G<Int>.self) ?? "nil", _mangledTypeName(A.C.self) ?? "nil")
}

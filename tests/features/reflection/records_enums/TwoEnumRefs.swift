class A38 {}; protocol Q38: AnyObject {}; enum E38 { case a(A38), b(A38), c(A38), d(A38), e, f, g }; enum X38 { case p(any Q38), q(A38), r([Int]), z }; enum Y38 { case s(String), t(String), u(String), v }
func valuesTwoEnumRefs() -> [Any] { [E38.e, E38.g, E38.b(A38()), X38.r([1]), X38.z, Y38.t("a"), Y38.v] }
func typesTwoEnumRefs() -> [Any.Type] { [E38.self, X38.self, Y38.self, E38?.self] }

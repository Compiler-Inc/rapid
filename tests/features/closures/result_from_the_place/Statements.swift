/// The statements of a closure are read after the call is settled, so a T that only they could say is what the place takes.
func form1() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x = 1; return x }, &s); return s + "\(b)" }
func form2() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ 1 }, &s); return s + "\(b)" }
func form3() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any? = make({ let x = 1; return x }, &s); return s + "\(b as Any)" }
func form4() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Int? = make({ let x = 1; return x }, &s); return s + "\(b as Any)" }
func form5() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Int? = make({ 1 }, &s); return s + "\(b as Any)" }
func form6() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Shape = make({ let x = Circle(); return x }, &s); return s + "\(type(of: b))" }
func form7() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Shape = make({ Circle() }, &s); return s + "\(type(of: b))" }
func form8() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: P = make({ let x = Dot(); return x }, &s); return s + "\(type(of: b))" }
func form9() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: P = make({ Dot() }, &s); return s + "\(type(of: b))" }
func form10() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ () -> Int in let x = 1; return x }, &s); return s + "\(b)" }
func form11() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any? = some({ let x = 1; return x }, &s); return s + "\(b as Any)" }
func form12() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Int? = some({ let x = 1; return x }, &s); return s + "\(b as Any)" }
func form13() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: [Any] = many({ let x = 1; return x }, &s); return s + "\(b)" }
func form14() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: [Int?] = many({ let x = 1; return x }, &s); return s + "\(b)" }
func form15() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = many({ let x = 1; return x }, &s); return s + "\(b)" }
func form16() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = pass(2, &s) { a in let x = a + 1; return x }; return s + "\(b)" }
func form17() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = pass(2, &s) { a in a + 1 }; return s + "\(b)" }
func form18() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Shape? = pass(2, &s) { a in let x = Circle(); return a > 1 ? x : x }; return s + "\(b != nil)" }
func form19() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = fails(&s) { let x = 1; return x }; return s + "\(b)" }
func form20() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b = make({ let x = 1; return x }, &s) as Any; return s + "\(b)" }
func form21() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b = make({ let x = 1; return x }, &s) as Int?; return s + "\(b as Any)" }
func form22() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b = anyOf(make({ let x = 1; return x }, &s)); return s + b }
func form23() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b = take(make({ let x = 1; return x }, &s)); return s + b }
func form24() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = [1, 2].map { a in let x = a + 1; return x }; return s + "\(b)" }
func form25() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: [Any] = [1, 2].map { a in let x = a + 1; return x }; return s + "\(b)" }
func form26() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: [Int?] = [1, 2].map { a in let x = a + 1; return x }; return s + "\(b)" }
func form27() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = Box(&s) { let x = 1; return x }; return s + "\(b)" }
func form28() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Box<Any> = Box(&s) { let x = 1; return x }; return s + "\(b)" }
func form29() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; var b: Any = 0; b = make({ let x = 1; return x }, &s); return s + "\(b)" }
func form30() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; var b: Int? = 0; b = make({ let x = 1; return x }, &s); return s + "\(b as Any)" }
func form31() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; func g() -> Any { make({ let x = 1; return x }, &s) }; let r = g(); return s + "\(r)" }
func form32() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; func g() -> Shape? { return make({ let x = Circle(); return x }, &s) }; let r = g(); return s + "\(r != nil)" }
func form33() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: (Any, Int) = (make({ let x = 1; return x }, &s), 1); return s + "\(b)" }
func form34() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: [Any] = [make({ let x = 1; return x }, &s)]; return s + "\(b)" }
func form35() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ if s.count > 100 { return 1 }; return 2 }, &t); return t + "\(b)" }
func form36() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x = "a"; print(x, terminator: ""); return x }, &s); return s + "\(b)" }
func form38() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x = make({ let y = 1; return y }, &t); return x }, &s); return s + t + "\(b)" }
func form39() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ switch t.count { case 0: 1; default: 2 } }, &s); return s + "\(b)" }
func form40() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ if t.isEmpty { 1 } else { 2 } }, &s); return s + "\(b)" }
func form41() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ do { return 1 } }, &s); return s + "\(b)" }
func form42() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ return 1 }, &s); return s + "\(b)" }
func form43() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ defer { t = "" }; return 1 }, &s); return s + "\(b)" }

/// The statements of a closure are read after the call is settled, so a T that only they could say is what the place takes.
func form44() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = two(1, &s) { let x = 2; return x }; return s + "\(b)" }
func form45() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = two("a", &s) { let x = "b"; return x }; return s + "\(b)" }
func form46() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let n: Int? = 1; let b: Any = opt(n, &s) { let x = 2; return x }; return s + "\(b)" }
func form47() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = opt(nil, &s) { let x = 2; return x }; return s + "\(b)" }
func form48() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = pair(&s, { let x = 2; return x }, { 1 }); return s + "\(b)" }
func form49() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = pair(&s, { let x = 2; return x }, { one() }); return s + "\(b)" }
func form50() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = pair(&s, { let x = 2; return x }, { let x = 3; return x }); return s + "\(b)" }
func form51() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = conv(&s, { let x = 2; return x }, { $0 + 1 }); return s + "\(b)" }
func form52() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = conv(&s, { let x = 2; return x }, { y in let z = y + 1; return z }); return s + "\(b)" }
func form53() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = lazyly(&s, one()); return s + "\(b)" }
func form54() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({}, &s); return s + "\(b)" }
func form55() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x: Void = (); return x }, &s); return s + "\(b)" }
func form56() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ t = "x" }, &s); return s + "\(b)" }
func form57() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ return if t.isEmpty { 1 } else { 2 } }, &s); return s + "\(b)" }
func form58() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ () in let x = 1; return x }, &s); return s + "\(b)" }
func form59() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: any P = make({ let x = Circle(); return x }, &s); return s + "\(type(of: b))" }
func form60() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: any P = bound(&s) { () -> Dot in let x = Dot(); return x }; return s + "\(b)" }
func form61() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Int = hash(&s) { let x = 1; return x }; return s + "\(b)" }
func form62() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: AnyHashable = hash(&s) { let x = 1; return x }; return s + "\(b)" }
func form63() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: AnyHashable = make({ let x = 1; return x }, &s); return s + "\(b)" }
func form64() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = Guarded(v: 4).with(&s) { v in let x = v; return x }; return s + "\(b)" }
func form65() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = Guarded(v: 4).with(&s) { $0 }; return s + "\(b)" }
func form66() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; do { let b: Any = try Guarded(v: 4).with(&s) { v in if v > 9 { throw E.e }; return v }; return s + "\(b)" } catch { return "" } }
func form67() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x = 1; return x }, &s) + 1; return s + "\(b)" }
func form68() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x: Int? = nil; return x }, &s) ?? 5; return s + "\(b)" }
func form69() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = (make({ let x = 1; return x }, &s)); return s + "\(b)" }
func form70() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x = (1, "a"); return x }, &s); return s + "\(b)" }
func form71() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x = 1; return (x, "a") }, &s); return s + "\(b)" }
func form72() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x: Int? = 1; return x }, &s) as Any; return s + "\(b)" }
func form73() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x = 1; if x > 0 { return 1 as Any }; return "a" }, &s); return s + "\(b)" }
func form74() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: [String: Any] = ["k": make({ let x = 1; return x }, &s)]; return s + "\(b)" }
func form75() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ func q() -> Int { 3 }; return q() }, &s); return s + "\(b)" }
func form76() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ for i in 0..<3 { if i == 2 { return i } }; return 0 }, &s); return s + "\(b)" }
func form77() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = two(one(), &s) { let x = 2; return x }; return s + "\(b)" }
func form78() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = make({ let x = Circle(); return x as Shape }, &s); return s + "\(b is Circle)" }
func form79() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: any Error = make({ let x = E.e; return x }, &s); return s + "\(b)" }
func form80() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: AnyObject = make({ let x = Circle(); return x }, &s); return s + "\(b is Circle)" }
func form81() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any.Type = make({ let x = Int.self; return x }, &s); return s + "\(b)" }
func form82() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any?? = make({ let x = 1; return x }, &s); return s + "\(b as Any)" }

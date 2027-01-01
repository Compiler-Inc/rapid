/// The statements of a closure are read after the call is settled, so a T that only they could say is what the place takes.
func form86() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Any = c ? make({ let x = 1; return x }, &s) : make({ let x = 2; return x }, &s); return s + "\(b)" }
func form87() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Any = c ? make({ let x = 1; return x }, &s) : make({ let x = "2"; return x }, &s); return s + "\(b)" }
func form88() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Any? = c ? make({ let x = 1; return x }, &s) : nil; return s + "\(b as Any)" }
func form89() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Any = if c { make({ let x = 1; return x }, &s) } else { 0 }; return s + "\(b)" }
func form90() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Any = switch c { case true: make({ let x = 1; return x }, &s); case false: "a" }; return s + "\(b)" }
func form91() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let q: Int? = nil; let b: Any = q ?? make({ let x = 1; return x }, &s); return s + "\(b)" }
func form93() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: [Any] = [make({ let x = 1; return x }, &s), 1, "a"]; return s + "\(b)" }
func form94() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Any = c ? make({ let x = 1; return x }, &s) as Any : 0; return s + "\(b)" }
func form97() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Any = (c ? make({ let x = 1; return x }, &s) : 0, 1); return s + "\(b)" }
func form99() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let b: Any = opt(nil, &s) { 2 }; return s + "\(b)" }
func form100() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Int? = c ? make({ let x = 1; return x }, &s) : 0; return s + "\(b as Any)" }
func form101() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Int? = c ? make({ let x = 1; return x }, &s) : nil; return s + "\(b as Any)" }
func form103() -> String { var s = "", t = ""; _ = (s, t); s = ""; t = ""; let c = t.isEmpty; let b: Shape = c ? make({ let x = Circle(); return x }, &s) : Shape(); return s + "\(b is Circle)" }

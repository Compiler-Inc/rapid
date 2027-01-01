class A { var n: Int? = 1; var x: Int? { get { print("get"); return n } set { print("set"); n = newValue } } }
func t(_ i: Int) -> Int { i }
class C01: A { override var x: Int? { didSet { print(oldValue ?? 0); let oldValue = 5; print("01", oldValue) } } }
class C02: A { override var x: Int? { didSet { do { let oldValue = 5; print("02", oldValue) }; print(oldValue ?? 0) } } }
class C03: A { override var x: Int? { didSet { do { let oldValue = 5; print("03", oldValue) } } } }
class C04: A { override var x: Int? { didSet { let oldValue = oldValue ?? 3; print("04", oldValue) } } }
class C05: A { override var x: Int? { didSet { func f() -> Int { oldValue ?? 1 }; print("05", f()) } } }

class C08: A { override var x: Int? { didSet { for oldValue in 0..<1 { print("08", oldValue) } } } }
class C09: A { override var x: Int? { didSet { if let oldValue = n { print("09", oldValue) } } } }
class C10: A { override var x: Int? { didSet { if let oldValue = n { print("10", oldValue) } else { print(oldValue ?? 0) } } } }
class C11: A { override var x: Int? { didSet { guard let oldValue = n else { return }; print("11", oldValue) } } }
class C12: A { override var x: Int? { didSet { guard let oldValue = n else { print(oldValue ?? 1); return }; print("12", oldValue) } } }
class C13: A { override var x: Int? { didSet { switch n { case let oldValue?: print("13", oldValue); case nil: break } } } }
class C14: A { override var x: Int? { didSet { switch n { case let oldValue?: print("14", oldValue); case nil: print(oldValue ?? 1) } } } }
class C15: A { override var x: Int? { didSet { while let oldValue = n { print("15", oldValue); break } } } }
class C16: A { override var x: Int? { didSet { let f = { [oldValue] in print("16", oldValue ?? 0) }; f() } } }
class C17: A { override var x: Int? { didSet { let f = { [oldValue = 3] in print("17", oldValue) }; f() } } }
class C18: A { override var x: Int? { didSet { let f = { oldValue in print("18", oldValue) }; f(3) } } }
class C19: A { override var x: Int? { didSet { struct T { var oldValue = 1; func f() -> Int { oldValue } }; print("19", T().f()) } } }
class C20: A { override var x: Int? { didSet { print("20", t(self.oldValue)) } }; let oldValue = 8 }
class C21: A { override var x: Int? { didSet { var y = 1 { didSet { print("21", oldValue) } }; y = 2; _ = y } } }
class C22: A { override var x: Int? { didSet { let (a, oldValue) = (1, 2); print("22", a, oldValue) } } }
class C23: A { override var x: Int? { didSet { let oldValue = 1, b = oldValue; print("23", b) } } }
class C24: A { override var x: Int? { didSet { do { throw E.e } catch let oldValue { print("24", oldValue) } } } }
class C25: A { override var x: Int? { didSet { print("25 \(oldValue ?? 0)") } } }
class C26: A { override var x: Int? { didSet { defer { print("26", oldValue ?? 0) } } } }
class C27: A { override var x: Int? { didSet { func f(_ a: Int = 2, oldValue: Int) { print("27", oldValue) }; f(oldValue: 2) } } }
class C28: A { override var x: Int? { didSet { let k = \A.n; print("28", self[keyPath: k] ?? 0) } } }
class C29: A { override var x: Int? { didSet { 
#if swift(>=5)
print("29", oldValue ?? 0)
#endif
} } }
class C30: A { override var x: Int? { didSet { repeat { let oldValue = 1; print("30", oldValue) } while (oldValue ?? 0) > 100 } } }
class C31: A { override var x: Int? { didSet { let s = if n == nil { 1 } else { oldValue ?? 2 }; print("31", s) } } }
class C32: A { override var x: Int? { didSet { lazy var oldValue = 6; print("32", oldValue) } } }
class C33: A { override var x: Int? { didSet(oldValue) { print("33") } } }
class C34: A { override var x: Int? { didSet { if n == nil { } else if let oldValue = n { print("34", oldValue) } } } }
enum E: Error { case e }
nonisolated(unsafe) let all: [A] = [C01(), C02(), C03(), C04(), C05(), C08(), C09(), C10(), C11(), C12(), C13(), C14(), C15(), C16(), C17()]
nonisolated(unsafe) let more: [A] = [C18(), C19(), C20(), C21(), C22(), C23(), C24(), C25(), C26(), C27(), C28(), C29(), C30(), C31(), C32(), C33(), C34()]
func here() { for a in all + more { print(type(of: a)); a.x = 7 } }

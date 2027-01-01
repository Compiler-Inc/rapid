func runS(_ f: @escaping @Sendable () -> Void) {}
func runN(_ f: @Sendable () -> Void) {}
func runM(_ f: @escaping @Sendable @MainActor () -> Void) {}
func runAuto(_ f: @autoclosure @Sendable () -> Int) {}
func snd(_ f: sending @escaping () -> Void) {}
func inc(_ n: inout Int) {}
final class SBox: Sendable { let k = 1 }
final class Box { var n = 0 }
struct Pt: Sendable { var x = 0; var y = 0; func show() {}; mutating func move() {} }
@propertyWrapper struct W: Sendable { var wrappedValue: Int }
func v01() { var n = 0; n += 1; runS { print(n) } }
func v02() { var n = 0; runS { n += 1 }; print(n) }
func v03() { var n = 0; n = 1; runN { print(n); print(n) } }
func v04() { var n = 0; runS { inc(&n) } }
func v05() { var p = Pt(); p.x = 1; runS { print(p.x) } }
func v06() { var p = Pt(); runS { p.x = 1 } }
func v07() { var p = Pt(); runS { p.move(); p.show() } }
func v08() { var n = 0; n += 1; runS { [n] in print(n) } }
func v09() { var n = 0; n += 1; Task { print(n) } }
func v10() { var n = 0; Task { n += 1 } }
func v11() { var n = 0; Task { n += 1 }; print(n) }
func v12() { var n = 0; snd { n += 1 } }
func v13() { var n = 0; snd { n += 1 }; print(n) }
@MainActor func v14() { var n = 0; runM { n += 1 } }
@MainActor func v15() { var n = 0; runS { n += 1 } }
func v16() { var n = 0; runM { n += 1 } }
@MainActor func v17() { var n = 0; Task { n += 1 }; print(n) }
@MainActor func v18() { var n = 0; Task.detached { n += 1 } }
func v19() async { var n = 0; n += 1; async let a = n; _ = await a }
func v20() async { var n = 0; async let a: Void = { n += 1 }(); _ = await a; print(n) }
func v21() { nonisolated(unsafe) var n = 0; runS { n += 1 } }
func v22() { @W var n = 0; runS { n += 1 } }
func v23() { @W var n = 0; runS { print(n) } }
func v24() { weak var w: SBox? = nil; runS { print(w as Any) } }
func v25() { lazy var n = 3; runS { print(n) } }
func v26() { var c: Int { 1 }; runS { print(c) } }
func v27() { var n: Int; n = 1; runS { print(n) } }
func v28() { let n: Int; n = 1; runS { print(n) } }
func v29() { runS { var n = 0; n += 1; let g = { n += 1 }; g() } }
func v30() { var n = 0; runS { let g = { n += 1 }; g() } }
func v31() { var n = 0; let g = { runS { n += 1 } }; g() }
func v32() { var n = 0; runS { runS { n += 1 } } }
func v33() { runS { var n = 0; runS { n += 1 } } }
func v34() { var n = 0; n = 2; runAuto(n) }
func v35() { var n = 0; n = 2; runAuto(n + n) }
func v36() { var n: Int? = 0; runS { n? += 1; print(n!) } }
func v37() { var b = Box(); b = Box(); runS { print(b) } }
func v38() { for var i in 0..<3 { i += 1; runS { print(i) } } }
func v39(_ o: Int?) { if var o { o += 1; runS { print(o) } } }
func v40(_ o: Int?) { switch o { case .some(var q): q += 1; runS { print(q) }; default: break } }
func v41() { var (a, b) = (1, 2); a += b; b += a; runS { print(a, b) } }
func v42() { var n = 0; @Sendable func g() { n += 1; print(n) }; runS(g) }
func v43() { var n = 0; @Sendable func g() { print(n) }; n += 1; g() }
func v44() { var a = [1]; runS { a.append(2); a[0] = 1; print(a[0], a.count) } }
func v45() { var n = 0; runS { (n, _) = (1, 2) } }
func v46() { var f: @Sendable () -> Void = {}; f = { print(1) }; runS { f() } }
func v47() { var n = 0; runS { print("\(n)") } }
func v48() { var n = 0; let k: @Sendable () -> Int = { n }; n = k() }
func v49() { var n = 0; runS { defer { n += 1 } } }
func v50() { var n = 0; runS { _ = \Pt.x; _ = type(of: n) } }
func l01() { func g() { print(1) }; runS { g() } }
func l02() { func g() { print(1) }; runS { g(); g() }; runS { g() } }
func l03(_ s: SBox) { func g() { print(s) }; func h() { g() }; runS { h() } }
func l04() { runS { func g() { print(1) }; g() } }
func l05() { @MainActor func g() { print(1) }; runS { Task { await g() } } }
func l06() { func g() async { print(1) }; Task { await g() } }
func l07() { func g() { print(1) }; Task { g() } }
func l08() { func g() { print(1) }; Task.detached { g() } }
@MainActor func l09() { func g() { print(1) }; Task { g() } }
@MainActor func l10() { func g() { print(1) }; Task.detached { await g() } }
func l11() { func g() { print(1) }; runS { runS { g() } } }
func l12() { func g() { print(1) }; runS { let k = { g() }; k() } }
func l13() { func g() { print(1) }; runS { let k = g; k() } }
func l14() { func g<T>(_ t: T) { print(t) }; runS { g(1) } }
func l15() { func g() { print(1) }; @Sendable func h() { g() }; runS(h) }
func l16() { var n = 0; func g() { n += 1 }; runS { g() }; print(n) }
func l17() { func g() -> Int { 1 }; runAuto(g()) }
func l18() async { func g() -> Int { 1 }; async let a = g(); _ = await a }
actor Ac { var s = 0; func l19() { func g() { s += 1 }; Task { g() } }; func l20() { func g() { s += 1 }; runS { g() } }; func l21() { func g() { print(1) }; Task.detached { await g() } } }
func l22() { func g(_ k: Int) { if k > 0 { g(k - 1) } }; runS { g(3) } }
func l23() { func g() { print(1) }; runS { [k = g] in k() } }
func l24() { func g() { print(1) }; runM { g() } }
@MainActor func l25() { func g() { print(1) }; runM { g() } }

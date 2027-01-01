import Foundation
final class Box { var n = 0 }
func runS(_ f: @escaping @Sendable () -> Void) {}
func e01() { func g() { print(1) }; runS(g) }
func e02(_ n: Int) { func g() { print(n) }; runS(g) }
func e03() { var n = 1; func g() { n += 1 }; g(); runS(g) }
func e04(_ b: Box) { func g() { print(b) }; let h: @Sendable () -> Void = g; h() }
func e05(_ f: @escaping () -> Void) { let h: @Sendable () -> Void = f; h(); let k = f as @Sendable () -> Void; k() }
func e06(_ f: (() -> Void)?) { let h: (@Sendable () -> Void)? = f; h?() }
struct H { var f: @Sendable () -> Void }
func e07(_ f: @escaping () -> Void) { _ = H(f: f); var h = H(f: {}); h.f = f; _ = h }
func e08(_ f: @escaping () -> Void) -> @Sendable () -> Void { return f }
final class C1: Sendable { lazy var b = Box(); lazy var i = 1 }
final class C2: Sendable { weak let w: Box? = nil; unowned let u: C2; init(_ u: C2) { self.u = u } }
@propertyWrapper struct W<T> { var wrappedValue: T }
final class C3: Sendable { @W var n = 1 }
struct S3: Sendable { @W var n = 1; @W var b = Box() }
enum E3 { @W static var n = 1 }
@MainActor class M { nonisolated let i = 1; nonisolated var c = 1 }
extension M { nonisolated static let k = 1; static let q = Box() }
func e09(_ m: M) { let f = m.zz; let g = M.zz; _ = (f, g) }
extension M { func zz() {}; nonisolated func yy() {}; func ax() async {} }
func e0a(_ m: M) { let f = m.yy; f(); let g = m.ax; _ = g }
@MainActor func e0b(_ m: M) { let f = m.zz; f(); let g: () -> Void = m.zz; g(); runS(m.zz) }
@MainActor func ui() {}
func e0c() { let g: () -> Void = ui; g(); let h: () async -> Void = ui; _ = h; let k = ui; _ = k }
@MainActor func e0d() { let g: () -> Void = ui; g(); [1].forEach { _ in ui() }; runS(ui) }
func e0e(_ b: Box) { let g: (Box) async -> Void = mt; _ = g; let h: @MainActor (Box) -> Void = nt; _ = h; let i: @MainActor (Box) async -> Void = at; _ = i }
@MainActor func mt(_ b: Box) {}
func nt(_ b: Box) {}
func at(_ b: Box) async {}
struct Pair { var n = 1 }
func takePlainInout(_ f: (inout Pair) -> Int) {}
func takeSendRes(_ f: (inout Pair) -> sending Int) {}
func takeSendBoth(_ f: (inout sending Pair) -> sending Int) {}
func fnSendIn(_ s: inout sending Pair) -> sending Int { s.n }
func fnPlainOut(_ s: inout Pair) -> Int { s.n }
func fnSendOut(_ s: inout Pair) -> sending Int { s.n }
func e0f() { takeSendRes(fnSendIn); takeSendRes(fnPlainOut); takePlainInout { (s: inout sending Pair) in s.n }; takeSendBoth(fnSendOut); takePlainInout(fnSendOut); takeSendBoth(\.n) }

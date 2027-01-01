import Foundation
final class Box { var n = 0 }
@globalActor actor G { static let shared = G() }
struct S1: Sendable { let b: Box, c: Int; let d: Box? }
struct S2: Sendable { var v: [Box]; let x: Box = Box(); nonisolated(unsafe) var u = Box(); static let s = 1; var comp: Box { Box() }; lazy var lz = Box() }
struct S3<T>: Sendable { let a: T?; let b: [T] }
struct S4<T: Sendable>: Sendable { let a: T?; let b: [T] }
struct S5<T> { let a: T }
extension S5: Sendable where T: Sendable {}
struct S6<T, U> { let a: T; let u: U }
extension S6: Sendable where T: Sendable {}
enum S7: Sendable { case a(Int, Box), b(x: Box), c(Int) ; indirect case d(S7) }
enum S8<T>: Error { case a(T) }
struct S9: Error { var b: Box }
final class C1: Sendable { let a = 1; var c: Int { 1 }; let f: () -> Void = {}; weak let w: C1? = nil; nonisolated(unsafe) var x = 1; private var z = 1 { didSet {} } }
final class C2: NSObject, Sendable { let a = 1 }
class C3 { let a = 1 }
final class C4: C3, Sendable { }
class C5: @unchecked Sendable { }
final class C6: C5 { var x = 1 }
final class C7: C5, Sendable { var x = 1 }
@MainActor final class C8: Sendable { var x = Box() }
@MainActor class C9: C3 { var x = Box() }
class C10: NSObject, Sendable { }
protocol PS: Sendable { }
struct S10: PS { let b: Box }
final class C11: PS { var x = 1 }
class C12: PS { }
struct S11: Sendable { let m: Any.Type; let s: any Sendable; let e: any Error; let k: KeyPath<S1, Int>; let p: UnsafePointer<Int>; let r: UnsafeMutableRawPointer; let o: OpaquePointer; let i: AnyIterator<Int>; let sel: Selector; let u: URL; let ur: URLRequest; let nd: NSDate; let ns: NSString; let q: DispatchQueue; let sub: Substring; let any: AnyHashable; let t: Task<Int, Never>; let ff: @MainActor () -> Void; let ob: NSObject; let st: AsyncStream<Int>; let cg: CGRect; let de: Decimal; let nt: Notification; let da: Data }
let g1 = 1, g2 = Box()
var g3: Int { get { 1 } set {} }
var g4 = 1 { didSet {} }
let g5: [String: Any] = [:]
let g6: any Error = CancellationError()
let g7: (Int, Box) = (1, Box())
@MainActor let g9 = Box()
let g10 = NSLock(), g11 = DateFormatter(), g12 = UserDefaults.standard
struct GS { static let a = Box(), b = 1; static var (c, d) = (1, 2); static weak var w: Box?; @MainActor static var m = 1; static private(set) var e = 1; static let f = { 1 }; static let g: @Sendable () -> Void = {} }
@MainActor class GC { static var a = 1; static let b = Box(); nonisolated static let c = 1 }
actor GA { static var a = 1; static let b = Box(); static let c = 1 }
extension Int { static var zz = 1 }
struct GG<T> { static var c: Int { 1 } }
protocol GP { static var x: Int { get } }
enum GE: GP { static var x = 1 }
func loc() { struct L { static var n = 1; static let b = Box() }; class LC: Sendable {} ; struct LS: Sendable { let b: Box } }

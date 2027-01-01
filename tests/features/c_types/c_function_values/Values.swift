import Darwin
import CoreGraphics

typealias CIntFn = @convention(c) (Int32) -> Int32
typealias CFreeFn = @convention(c) (UnsafeMutableRawPointer?) -> Void
typealias CStrerrFn = @convention(c) (Int32) -> UnsafeMutablePointer<CChar>?
typealias CStrlenFn = @convention(c) (UnsafePointer<CChar>) -> Int
typealias CStrcmpFn = @convention(c) (UnsafePointer<CChar>?, UnsafePointer<CChar>?) -> Int32
typealias CAtan2Fn = @convention(c) (Double, Double) -> Double
typealias CGetpidFn = @convention(c) () -> Int32
typealias CQuadMakeFn = @convention(c) (Int64, Int64) -> CFVQuad
typealias CQuadSumFn = @convention(c) (CFVQuad) -> Int64

let globalCAbs: CIntFn = abs
let globalSwiftAbs: @Sendable (Int32) -> Int32 = abs
let globalCFree: CFreeFn = free
let globalSwiftFree: @Sendable (UnsafeMutableRawPointer?) -> Void = free

func applyGeneric<T, U>(_ x: T, _ f: (T) -> U) -> U { f(x) }
func takeC(_ x: Int32, _ f: CIntFn) -> Int32 { f(x) }
func takeSwift(_ x: Int32, _ f: (Int32) -> Int32) -> Int32 { f(x) }
func takeSendable(_ x: Int32, _ f: @Sendable (Int32) -> Int32) -> Int32 { f(x) }
func takeOptional(_ x: Int32, _ f: ((Int32) -> Int32)?) -> Int32 { f!(x) }
func takeOptionalC(_ x: Int32, _ f: CIntFn?) -> Int32 { f!(x) }
func takeBlock(_ x: Int32, _ f: @convention(block) (Int32) -> Int32) -> Int32 { f(x) }

func keepAbort() -> () -> Never { abort }

func cFunctionValues() -> String {
    var parts: [String] = []

    // Standard C function as @convention(c), Swift closure, global, array, generic, optional, @Sendable, block
    let cAbs: CIntFn = abs
    let sAbs: (Int32) -> Int32 = abs
    let listC: [CIntFn] = [abs, globalCAbs, cfv_triple, { $0 + 1 }]
    let listS: [(Int32) -> Int32] = [abs, globalSwiftAbs, cfv_triple, { $0 * 2 }]
    parts.append("abs \(cAbs(-7)) \(sAbs(-9)) \(globalCAbs(-3)) \(globalSwiftAbs(-4))")
    parts.append("pass \(takeC(-11, abs)) \(takeSwift(-12, abs)) \(takeSendable(-13, abs)) \(takeOptional(-14, abs)) \(takeOptionalC(-15, abs)) \(takeBlock(-16, abs))")
    parts.append("gen \(applyGeneric(Int32(-42), abs)) \(listC.map { $0(-5) }) \(listS.map { $0(-5) })")

    // Inline C function passed as @convention(c) and Swift closure
    parts.append("inline \(takeC(6, cfv_triple)) \(takeSwift(6, cfv_triple)) \(applyGeneric(Int32(6), cfv_triple))")

    // Void return and optional raw pointer param (free)
    let cFree: CFreeFn = free
    let sFree: (UnsafeMutableRawPointer?) -> Void = free
    cFree(malloc(16))
    sFree(malloc(16))
    globalCFree(malloc(16))
    globalSwiftFree(malloc(16))
    cFree(nil)
    sFree(nil)
    parts.append("free ok")

    // Optional pointer return (strerror)
    let cErr: CStrerrFn = strerror
    let sErr: (Int32) -> UnsafeMutablePointer<CChar>? = strerror
    let e1 = String(cString: cErr(ENOENT)!)
    let e2 = String(cString: sErr(ENOENT)!)
    let e3 = String(cString: applyGeneric(ENOENT, strerror)!)
    parts.append("strerror \(e1 == e2 && e2 == e3 && !e1.isEmpty)")

    // Pointer params (strlen, strcmp)
    let cLen: CStrlenFn = strlen
    let sLen: (UnsafePointer<CChar>) -> Int = strlen
    let l1 = "hello world".withCString { cLen($0) }
    let l2 = "hello world".withCString { sLen($0) }
    let l3 = "hello world".withCString { applyGeneric($0, strlen) }
    let cCmp: CStrcmpFn = strcmp
    let sCmp: (UnsafePointer<CChar>, UnsafePointer<CChar>) -> Int32 = strcmp
    let cmp1 = "abc".withCString { a in "abd".withCString { b in cCmp(a, b) < 0 } }
    let cmp2 = "abc".withCString { a in "abd".withCString { b in sCmp(a, b) < 0 } }
    parts.append("str \(l1) \(l2) \(l3) \(cmp1) \(cmp2)")

    // Floating-point, 0-arg, Never-return C functions
    let cAtan: CAtan2Fn = atan2
    let sAtan: (Double, Double) -> Double = atan2
    let a1 = Int((cAtan(1.0, 1.0) * 1000.0).rounded())
    let a2 = Int((sAtan(1.0, 1.0) * 1000.0).rounded())
    let cPid: CGetpidFn = getpid
    let sPid: () -> Int32 = getpid
    let _ = keepAbort()
    parts.append("misc \(a1) \(a2) \(cPid() == sPid() && cPid() > 0)")

    // Inline C functions with multi-word C struct return/param + CoreGraphics struct & import-as-member
    let cQuad: CQuadMakeFn = cfv_make_quad
    let sQuad: (Int64, Int64) -> CFVQuad = cfv_make_quad
    let cSum: CQuadSumFn = cfv_sum_quad
    let sSum: (CFVQuad) -> Int64 = cfv_sum_quad
    let q1 = cSum(cQuad(3, 4))
    let q2 = sSum(sQuad(5, 6))
    let cRect: @convention(c) (CGFloat, CGFloat, CGFloat, CGFloat) -> CGRect = CGRectMake
    let sInset: (CGRect, CGFloat, CGFloat) -> CGRect = CGRectInset
    let r = sInset(cRect(0, 0, 100, 50), 5, 10)
    let boundInset: (CGFloat, CGFloat) -> CGRect = r.insetBy
    let r2 = boundInset(2, 3)
    parts.append("struct \(q1) \(q2) \(Int(r2.origin.x)) \(Int(r2.origin.y)) \(Int(r2.size.width)) \(Int(r2.size.height))")

    return parts.joined(separator: "\n")
}

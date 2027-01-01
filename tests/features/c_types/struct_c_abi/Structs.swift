import CoreGraphics
import CoreMedia
import Foundation
import simd

func callBool(_ f: @convention(c) (DarwinBoolean) -> DarwinBoolean, _ b: DarwinBoolean) -> DarwinBoolean { f(b) }
func flipBool() -> @convention(c) (DarwinBoolean) -> DarwinBoolean { { b in DarwinBoolean(!b.boolValue) } }

func callVec4D(_ f: @convention(c) (SIMD4<Double>) -> SIMD4<Double>, _ v: SIMD4<Double>) -> SIMD4<Double> { f(v) }
func bumpVec4D() -> @convention(c) (SIMD4<Double>) -> SIMD4<Double> {
    { v in SIMD4<Double>(v.x + 1, v.y + 2, v.z + 3, v.w + 4) }
}

func callVec3D(_ f: @convention(c) (SIMD3<Double>) -> SIMD3<Double>, _ v: SIMD3<Double>) -> SIMD3<Double> { f(v) }
func scaleVec3D() -> @convention(c) (SIMD3<Double>) -> SIMD3<Double> {
    { v in SIMD3<Double>(v.x * 2, v.y * 3, v.z * 4) }
}

func callPoint(_ f: @convention(c) (CGPoint) -> CGPoint, _ p: CGPoint) -> CGPoint { f(p) }
func shiftPoint() -> @convention(c) (CGPoint) -> CGPoint { { p in CGPoint(x: p.x + 3, y: p.y - 2) } }

func callRect(_ f: @convention(c) (CGRect) -> CGRect, _ r: CGRect) -> CGRect { f(r) }
func growRect() -> @convention(c) (CGRect) -> CGRect {
    { r in CGRect(x: r.origin.x + 1, y: r.origin.y + 2, width: r.size.width * 2, height: r.size.height * 3) }
}

func callAffine(_ f: @convention(c) (CGAffineTransform) -> CGAffineTransform, _ t: CGAffineTransform) -> CGAffineTransform { f(t) }
func bumpAffine() -> @convention(c) (CGAffineTransform) -> CGAffineTransform {
    { t in CGAffineTransform(a: t.a + 1, b: t.b + 2, c: t.c + 3, d: t.d + 4, tx: t.tx + 5, ty: t.ty + 6) }
}

func callTime(_ f: @convention(c) (CMTime) -> CMTime, _ t: CMTime) -> CMTime { f(t) }
func shiftTime() -> @convention(c) (CMTime) -> CMTime {
    { t in CMTime(value: t.value + 50, timescale: t.timescale, flags: t.flags, epoch: t.epoch + 2) }
}

func callMatrix(_ f: @convention(c) (simd_float4x4) -> simd_float4x4, _ m: simd_float4x4) -> simd_float4x4 { f(m) }
func bumpMatrix() -> @convention(c) (simd_float4x4) -> simd_float4x4 {
    { m in var r = m; r.columns.0.x += 5; r.columns.3.w += 7; return r }
}

func callSpilled(
    _ f: @convention(c) (Double, Double, Double, Double, Double, Double, Double, CGRect, Double) -> CGRect,
    _ r: CGRect
) -> CGRect {
    f(1, 2, 3, 4, 5, 6, 7, r, 10)
}

func spillRect() -> @convention(c) (Double, Double, Double, Double, Double, Double, Double, CGRect, Double) -> CGRect {
    { a, b, c, d, e, f, g, r, tail in
        CGRect(x: r.origin.x + a + b + c + d + e + f + g, y: r.origin.y + tail, width: r.size.width, height: r.size.height)
    }
}

func runStructs() -> String {
    let b1 = callBool(flipBool(), DarwinBoolean(true)).boolValue
    let b2 = callBool(flipBool(), DarwinBoolean(false)).boolValue
    let v4 = callVec4D(bumpVec4D(), SIMD4<Double>(10, 20, 30, 40))
    let v3 = callVec3D(scaleVec3D(), SIMD3<Double>(2, 3, 4))
    let p = callPoint(shiftPoint(), CGPoint(x: 4, y: 9))
    let r = callRect(growRect(), CGRect(x: 1, y: 2, width: 3, height: 4))
    let af = callAffine(bumpAffine(), CGAffineTransform(a: 1, b: 2, c: 3, d: 4, tx: 5, ty: 6))
    let tm = callTime(shiftTime(), CMTime(value: 10, timescale: 600, flags: .valid, epoch: 1))
    let mat = callMatrix(bumpMatrix(), matrix_identity_float4x4)
    let sp = callSpilled(spillRect(), CGRect(x: 2, y: 3, width: 4, height: 5))
    return [
        "bool \(b1) \(b2)",
        "v4 \(Int(v4.x)) \(Int(v4.y)) \(Int(v4.z)) \(Int(v4.w))",
        "v3 \(Int(v3.x)) \(Int(v3.y)) \(Int(v3.z))",
        "pt \(Int(p.x)) \(Int(p.y))",
        "rect \(Int(r.origin.x)) \(Int(r.origin.y)) \(Int(r.size.width)) \(Int(r.size.height))",
        "aff \(Int(af.a)) \(Int(af.b)) \(Int(af.c)) \(Int(af.d)) \(Int(af.tx)) \(Int(af.ty))",
        "time \(tm.value) \(tm.timescale) \(tm.epoch)",
        "mat \(Int(mat.columns.0.x)) \(Int(mat.columns.3.w))",
        "spill \(Int(sp.origin.x)) \(Int(sp.origin.y)) \(Int(sp.size.width)) \(Int(sp.size.height))"
    ].joined(separator: "\n")
}

import CoreGraphics
import Foundation
import OSLog
import os
import simd

let mathLog = Logger(subsystem: "tests.transparent-oslog", category: "math")
let poster = OSSignposter(subsystem: "tests.transparent-oslog", category: "sp")

func runMath(_ scale: Float) -> (Float, Double, Double, Int) {
    let m2 = simd_float2x2(diagonal: SIMD2<Float>(2, 3))
    let v2 = m2 * SIMD2<Float>(4, 5)

    let m3 = simd_float3x3(diagonal: SIMD3<Float>(1, 2, 3))
    let v3 = m3 * SIMD3<Float>(2, 3, 4)

    var m4 = simd_float4x4(diagonal: SIMD4<Float>(1, 2, 3, 4))
    let m4b = simd_float4x4(diagonal: SIMD4<Float>(2, 1, 2, 1))
    let mulMat: (simd_float4x4, simd_float4x4) -> simd_float4x4 = (*)
    let prod = mulMat(m4, m4b)
    m4 *= m4b
    let scaled = scale * m4
    let v4 = scaled * SIMD4<Float>(1, 1, 1, 1)

    let d4 = simd_double4x4(diagonal: SIMD4<Double>(2, 2, 2, 2))
    let d4p = d4 * d4

    var q = simd_quatf(angle: 0, axis: SIMD3<Float>(0, 0, 1))
    let q2 = simd_quatf(ix: 0, iy: 0, iz: 0, r: 1)
    let qp = q * q2
    q *= q2

    let (lgVal, lgSign) = lgamma(CGFloat(5.0))
    let lgFn: (CGFloat) -> (CGFloat, Int) = lgamma
    let (lgVal2, _) = lgFn(CGFloat(5.0))

    let total = v2.x + v2.y + v3.z + prod.columns.0.x + v4.x + qp.real + q.real
    let dTotal = d4p.columns.3.w
    let lgDiff = Double(lgVal - lgVal2)

    poster.emitEvent("math-done", "total=\(Int(total), privacy: .public)")
    let st = poster.beginInterval("math-step", "scale=\(Int(scale))")
    poster.endInterval("math-step", st)
    let kept = poster.withIntervalSignpost("math-wrap", "ok 100%") { Int(total) }

    mathLog.notice("math total=\(kept, privacy: .public) d=\(Int(dTotal), privacy: .public) 100%")
    mathLog.log(level: scale > 1 ? .error : .default, "lg=\(Double(lgVal), format: .fixed(precision: 2), privacy: .public) sign=\(lgSign, privacy: .public)")

    return (total, dTotal, lgDiff, lgSign)
}

func readMathLog() throws {
    let store = try OSLogStore(scope: .currentProcessIdentifier)
    let pred = NSPredicate(format: "subsystem == %@", "tests.transparent-oslog")
    for case let entry as OSLogEntryLog in try store.getEntries(matching: pred) {
        print(entry.category, entry.level.rawValue, entry.composedMessage, "|", entry.formatString)
    }
}

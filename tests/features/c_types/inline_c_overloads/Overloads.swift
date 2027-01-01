import Dispatch
import Spatial
import simd

/// Exercises inline C bodies that rely on:
/// 1. `double` vs `long double` disambiguation in `<tgmath.h>` / `simd` (`simd_min`, `simd_max`, `simd_precise_length`, `simd_fract`, `simd_sign`).
/// 2. C overload resolution by implicit conversion / vector splat (`simd_sign`, `simd_fract` on vectors, `Spatial` overloads).
/// 3. Renamed `_Z` overloads in `Spatial` (`SPAngleSin`, `SPAngleCos`, `SPAffineTransform3DIsTranslation`, `SPProjectiveTransform3DMakeWithRightHandPerspective`).
/// 4. `__builtin_convertvector` (`simd_char` on `simd_short2`).
/// 5. Asm-suffixed C functions (`dispatch_queue_create_with_target$V2` via `DispatchQueue(label:attributes:target:)`).
/// 6. Scalar math builtins (`Double.squareRoot()`, `Float.squareRoot()`, `Double.remainder(dividingBy:)`).
func checkSimdOverloads() -> [String] {
    let mn = simd_min(3.5, -2.25)
    let mx = simd_max(3.5, -2.25)
    let s1 = simd_sign(-4.0)
    let s2 = simd_sign(0.0)
    let s3 = simd_sign(7.5)
    let len = simd_precise_length(SIMD3<Double>(3.0, 4.0, 0.0))
    let fr = simd_fract(3.25)
    let vf = simd_fract(SIMD2<Float>(1.5, -0.25))
    let vs = simd_sign(SIMD2<Float>(-3.0, 2.0))
    let vc = simd_char(SIMD2<Int16>(65, -3))
    return [
        "\(mn) \(mx)",
        "\(s1) \(s2) \(s3)",
        "\(len) \(fr)",
        "\(vf.x) \(vf.y)",
        "\(vs.x) \(vs.y)",
        "\(vc.x) \(vc.y)",
    ]
}

func checkMathAndDispatch() -> [String] {
    let dSqrt = (9.0 as Double).squareRoot()
    let fSqrt = (16.0 as Float).squareRoot()
    let dRem = (7.0 as Double).remainder(dividingBy: 4.0)
    let target = DispatchQueue(label: "test.target")
    let serial = DispatchQueue(label: "test.serial", target: target)
    let concurrent = DispatchQueue(label: "test.concurrent", attributes: .concurrent, target: target)
    let out = serial.sync { 40 } + concurrent.sync { 2 }
    let angle = Angle2D(radians: 0.0)
    let sc = "\(Int(__SPAngleSin(angle))) \(Int(__SPAngleCos(angle)))"
    let proj = ProjectiveTransform3D(fovyRadians: 1.0, aspectRatio: 2.0, nearZ: 0.1, farZ: 100.0)
    let is3D = proj.is3DProjection()
    let projOk = proj.matrix.columns.0.x > 0
    return [
        "\(dSqrt) \(fSqrt) \(dRem)",
        "\(out)",
        "\(sc) \(is3D) \(projOk)",
    ]
}

#include "../compiler/math_simd_emit.h"
#include <assert.h>
#include <unistd.h>

/* Geometry tests. */

static const char geometry_tests[] =
    "@_silgen_name(\"ms_point_apply\") func msPointApply(_ p: CGPoint, _ t: CGAffineTransform) -> CGPoint\n"
    "@_silgen_name(\"ms_point_equal\") func msPointEqual(_ p: CGPoint, _ q: CGPoint) -> Bool\n"
    "@_silgen_name(\"ms_point_offset\") func msPointOffset(_ p: CGPoint, _ dx: CGFloat, _ dy: CGFloat) -> CGPoint\n"
    "@_silgen_name(\"ms_size_apply\") func msSizeApply(_ s: CGSize, _ t: CGAffineTransform) -> CGSize\n"
    "@_silgen_name(\"ms_size_equal\") func msSizeEqual(_ s: CGSize, _ q: CGSize) -> Bool\n"
    "@_silgen_name(\"ms_vector_add\") func msVectorAdd(_ v: CGVector, _ w: CGVector) -> CGVector\n"
    "@_silgen_name(\"ms_vector_scale\") func msVectorScale(_ v: CGVector, _ s: CGFloat) -> CGVector\n"
    "@_silgen_name(\"ms_vector_length\") func msVectorLength(_ v: CGVector) -> CGFloat\n"
    "@_silgen_name(\"ms_vector_apply\") func msVectorApply(_ v: CGVector, _ t: CGAffineTransform) -> CGVector\n"
    "@_silgen_name(\"ms_rect_offset\") func msRectOffset(_ r: CGRect, _ dx: CGFloat, _ dy: CGFloat) -> CGRect\n"
    "@_silgen_name(\"ms_rect_inset\") func msRectInset(_ r: CGRect, _ dx: CGFloat, _ dy: CGFloat) -> CGRect\n"
    "@_silgen_name(\"ms_rect_union\") func msRectUnion(_ r: CGRect, _ s: CGRect) -> CGRect\n"
    "@_silgen_name(\"ms_rect_intersection\") func msRectIntersection(_ r: CGRect, _ s: CGRect) -> CGRect\n"
    "@_silgen_name(\"ms_rect_contains_point\") func msRectContainsPoint(_ r: CGRect, _ p: CGPoint) -> Bool\n"
    "@_silgen_name(\"ms_rect_contains_rect\") func msRectContainsRect(_ r: CGRect, _ s: CGRect) -> Bool\n"
    "@_silgen_name(\"ms_rect_intersects\") func msRectIntersects(_ r: CGRect, _ s: CGRect) -> Bool\n"
    "@_silgen_name(\"ms_rect_apply\") func msRectApply(_ r: CGRect, _ t: CGAffineTransform) -> CGRect\n"
    "@_silgen_name(\"ms_rect_equal\") func msRectEqual(_ r: CGRect, _ s: CGRect) -> Bool\n"
    "@_silgen_name(\"ms_transform_identity\") func msTransformIdentity() -> CGAffineTransform\n"
    "@_silgen_name(\"ms_transform_concat\") func msTransformConcat(_ a: CGAffineTransform, _ b: CGAffineTransform) -> CGAffineTransform\n"
    "@_silgen_name(\"ms_transform_invert\") func msTransformInvert(_ a: CGAffineTransform) -> CGAffineTransform\n"
    "@_silgen_name(\"ms_transform_translate\") func msTransformTranslate(_ a: CGAffineTransform, _ tx: CGFloat, _ ty: CGFloat) -> CGAffineTransform\n"
    "@_silgen_name(\"ms_transform_scale\") func msTransformScale(_ a: CGAffineTransform, _ sx: CGFloat, _ sy: CGFloat) -> CGAffineTransform\n"
    "@_silgen_name(\"ms_transform_rotate\") func msTransformRotate(_ a: CGAffineTransform, _ angle: CGFloat) -> CGAffineTransform\n"
    "@_silgen_name(\"ms_transform_equal\") func msTransformEqual(_ a: CGAffineTransform, _ b: CGAffineTransform) -> Bool\n"
    "\n"
    "private func sameGeometry(_ x: CGFloat, _ y: CGFloat) {\n"
    "    precondition(x.bitPattern == y.bitPattern || (x.isNaN && y.isNaN))\n"
    "}\n"
    "private func sameGeometry(_ p: CGPoint, _ q: CGPoint) {\n"
    "    sameGeometry(p.x, q.x)\n"
    "    sameGeometry(p.y, q.y)\n"
    "}\n"
    "private func sameGeometry(_ a: CGSize, _ b: CGSize) {\n"
    "    sameGeometry(a.width, b.width)\n"
    "    sameGeometry(a.height, b.height)\n"
    "}\n"
    "private func sameGeometry(_ a: CGRect, _ b: CGRect) {\n"
    "    sameGeometry(a.origin, b.origin)\n"
    "    sameGeometry(a.size, b.size)\n"
    "}\n"
    "private func sameGeometry(_ a: CGAffineTransform, _ b: CGAffineTransform) {\n"
    "    sameGeometry(a.a, b.a)\n"
    "    sameGeometry(a.b, b.b)\n"
    "    sameGeometry(a.c, b.c)\n"
    "    sameGeometry(a.d, b.d)\n"
    "    sameGeometry(a.tx, b.tx)\n"
    "    sameGeometry(a.ty, b.ty)\n"
    "}\n";

static const char geometry_checks[] =
    "\n"
    "func testGeometry() {\n"
    "    let transforms: [CGAffineTransform] = [\n"
    "        .identity, .init(translationX: -11.5, y: 8),\n"
    "        .init(rotationAngle: 0.73), .init(scaleX: -2.75, y: 0.5),\n"
    "        .init(a: 1, b: 2, c: 3, d: 6, tx: -7, ty: 9),\n"
    "        .init(a: 3, b: -5.25, c: 0.125, d: -6, tx: 4.25, ty: 8)]\n"
    "    let rects: [CGRect] = [\n"
    "        .null, .infinite, .zero, .init(x: 4, y: -8, width: 6, height: 11),\n"
    "        .init(x: 10, y: 0, width: 6, height: 9),\n"
    "        .init(x: 9, y: 2, width: -2, height: -5)]\n"
    "    let points: [CGPoint] = [.zero, .init(x: -0.0, y: 0), .init(x: 4, y: -8),\n"
    "        .init(x: 10, y: 3), .init(x: 7.75, y: -3.5), .init(x: CGFloat.nan, y: 0)]\n"
    "    sameGeometry(msTransformIdentity(), .identity)\n"
    "    for t in transforms {\n"
    "        sameGeometry(msTransformInvert(t), t.inverted())\n"
    "        sameGeometry(msTransformTranslate(t, 3, -7), t.translatedBy(x: 3, y: -7))\n"
    "        sameGeometry(msTransformScale(t, -2.25, 4), t.scaledBy(x: -2.25, y: 4))\n"
    "        sameGeometry(msTransformRotate(t, -0.4), t.rotated(by: -0.4))\n"
    "        for u in transforms {\n"
    "            precondition(msTransformEqual(t, u) == (t == u))\n"
    "            sameGeometry(msTransformConcat(t, u), t.concatenating(u))\n"
    "        }\n"
    "    }\n"
    "    for r in rects {\n"
    "        sameGeometry(msRectOffset(r, -1, 3), r.offsetBy(dx: -1, dy: 3))\n"
    "        sameGeometry(msRectInset(r, 4, -2), r.insetBy(dx: 4, dy: -2))\n"
    "        for s in rects {\n"
    "            sameGeometry(msRectUnion(r, s), r.union(s))\n"
    "            sameGeometry(msRectIntersection(r, s), r.intersection(s))\n"
    "            precondition(msRectContainsRect(r, s) == r.contains(s))\n"
    "            precondition(msRectIntersects(r, s) == r.intersects(s))\n"
    "            precondition(msRectEqual(r, s) == (r == s))\n"
    "        }\n"
    "        for p in points { precondition(msRectContainsPoint(r, p) == r.contains(p)) }\n"
    "        for t in transforms { sameGeometry(msRectApply(r, t), r.applying(t)) }\n"
    "    }\n"
    "    for p in points {\n"
    "        let s = CGSize(width: p.x, height: p.y)\n"
    "        let v = CGVector(dx: p.x, dy: p.y)\n"
    "        for q in points {\n"
    "            let u = CGSize(width: q.x, height: q.y)\n"
    "            precondition(msPointEqual(p, q) == (p == q))\n"
    "            precondition(msSizeEqual(s, u) == (s == u))\n"
    "            let sum = CGPoint(x: p.x + q.x, y: p.y + q.y)\n"
    "            sameGeometry(msPointOffset(p, q.x, q.y), sum)\n"
    "            let w = msVectorAdd(v, CGVector(dx: q.x, dy: q.y))\n"
    "            sameGeometry(CGPoint(x: w.dx, y: w.dy), sum)\n"
    "        }\n"
    "        let scaled = msVectorScale(v, -2.5)\n"
    "        sameGeometry(scaled.dx, -2.5 * p.x)\n"
    "        sameGeometry(scaled.dy, -2.5 * p.y)\n"
    "        for t in transforms {\n"
    "            sameGeometry(msPointApply(p, t), p.applying(t))\n"
    "            sameGeometry(msSizeApply(s, t), s.applying(t))\n"
    "            let w = msVectorApply(v, t)\n"
    "            sameGeometry(CGSize(width: w.dx, height: w.dy), s.applying(t))\n"
    "        }\n"
    "    }\n"
    "    for x: CGFloat in [0, -0.0, -3, .leastNonzeroMagnitude, 1e-300, 1e300, .infinity, .nan] {\n"
    "        sameGeometry(msVectorLength(CGVector(dx: x, dy: x / 2)), hypot(x, x / 2))\n"
    "    }\n"
    "}\n";

/* SIMD tests. */
static const char simd_float[] =
    "@_silgen_name(\"ms_float2_dot\") func float2dot(_ a: SIMD2<Float>, _ b: SIMD2<Float>) -> Float\n"
    "@_silgen_name(\"ms_float2_length\") func float2length(_ a: SIMD2<Float>) -> Float\n"
    "@_silgen_name(\"ms_float2_normalize\") func float2normalize(_ a: SIMD2<Float>) -> SIMD2<Float>\n"
    "@_silgen_name(\"ms_float2_clamp\") func float2clamp(_ a: SIMD2<Float>, _ b: SIMD2<Float>, _ c: SIMD2<Float>) -> SIMD2<Float>\n"
    "@_silgen_name(\"ms_float2_lerp\") func float2lerp(_ a: SIMD2<Float>, _ b: SIMD2<Float>, _ c: Float) -> SIMD2<Float>\n"
    "@_silgen_name(\"ms_float2_mix\") func float2mix(_ a: SIMD2<Float>, _ b: SIMD2<Float>, _ c: SIMD2<Float>) -> SIMD2<Float>\n"
    "@_silgen_name(\"ms_float3_dot\") func float3dot(_ a: SIMD3<Float>, _ b: SIMD3<Float>) -> Float\n"
    "@_silgen_name(\"ms_float3_length\") func float3length(_ a: SIMD3<Float>) -> Float\n"
    "@_silgen_name(\"ms_float3_normalize\") func float3normalize(_ a: SIMD3<Float>) -> SIMD3<Float>\n"
    "@_silgen_name(\"ms_float3_clamp\") func float3clamp(_ a: SIMD3<Float>, _ b: SIMD3<Float>, _ c: SIMD3<Float>) -> SIMD3<Float>\n"
    "@_silgen_name(\"ms_float3_lerp\") func float3lerp(_ a: SIMD3<Float>, _ b: SIMD3<Float>, _ c: Float) -> SIMD3<Float>\n"
    "@_silgen_name(\"ms_float3_mix\") func float3mix(_ a: SIMD3<Float>, _ b: SIMD3<Float>, _ c: SIMD3<Float>) -> SIMD3<Float>\n"
    "@_silgen_name(\"ms_float3_cross\") func float3cross(_ a: SIMD3<Float>, _ b: SIMD3<Float>) -> SIMD3<Float>\n"
    "@_silgen_name(\"ms_float4_dot\") func float4dot(_ a: SIMD4<Float>, _ b: SIMD4<Float>) -> Float\n"
    "@_silgen_name(\"ms_float4_length\") func float4length(_ a: SIMD4<Float>) -> Float\n"
    "@_silgen_name(\"ms_float4_normalize\") func float4normalize(_ a: SIMD4<Float>) -> SIMD4<Float>\n"
    "@_silgen_name(\"ms_float4_clamp\") func float4clamp(_ a: SIMD4<Float>, _ b: SIMD4<Float>, _ c: SIMD4<Float>) -> SIMD4<Float>\n"
    "@_silgen_name(\"ms_float4_lerp\") func float4lerp(_ a: SIMD4<Float>, _ b: SIMD4<Float>, _ c: Float) -> SIMD4<Float>\n"
    "@_silgen_name(\"ms_float4_mix\") func float4mix(_ a: SIMD4<Float>, _ b: SIMD4<Float>, _ c: SIMD4<Float>) -> SIMD4<Float>\n";

static const char simd_double[] =
    "@_silgen_name(\"ms_double2_dot\") func double2dot(_ a: SIMD2<Double>, _ b: SIMD2<Double>) -> Double\n"
    "@_silgen_name(\"ms_double2_length\") func double2length(_ a: SIMD2<Double>) -> Double\n"
    "@_silgen_name(\"ms_double2_normalize\") func double2normalize(_ a: SIMD2<Double>) -> SIMD2<Double>\n"
    "@_silgen_name(\"ms_double2_clamp\") func double2clamp(_ a: SIMD2<Double>, _ b: SIMD2<Double>, _ c: SIMD2<Double>) -> SIMD2<Double>\n"
    "@_silgen_name(\"ms_double2_lerp\") func double2lerp(_ a: SIMD2<Double>, _ b: SIMD2<Double>, _ c: Double) -> SIMD2<Double>\n"
    "@_silgen_name(\"ms_double2_mix\") func double2mix(_ a: SIMD2<Double>, _ b: SIMD2<Double>, _ c: SIMD2<Double>) -> SIMD2<Double>\n"
    "@_silgen_name(\"ms_double3_dot\") func double3dot(_ a: SIMD3<Double>, _ b: SIMD3<Double>) -> Double\n"
    "@_silgen_name(\"ms_double3_length\") func double3length(_ a: SIMD3<Double>) -> Double\n"
    "@_silgen_name(\"ms_double3_normalize\") func double3normalize(_ a: SIMD3<Double>) -> SIMD3<Double>\n"
    "@_silgen_name(\"ms_double3_clamp\") func double3clamp(_ a: SIMD3<Double>, _ b: SIMD3<Double>, _ c: SIMD3<Double>) -> SIMD3<Double>\n"
    "@_silgen_name(\"ms_double3_lerp\") func double3lerp(_ a: SIMD3<Double>, _ b: SIMD3<Double>, _ c: Double) -> SIMD3<Double>\n"
    "@_silgen_name(\"ms_double3_mix\") func double3mix(_ a: SIMD3<Double>, _ b: SIMD3<Double>, _ c: SIMD3<Double>) -> SIMD3<Double>\n"
    "@_silgen_name(\"ms_double3_cross\") func double3cross(_ a: SIMD3<Double>, _ b: SIMD3<Double>) -> SIMD3<Double>\n"
    "@_silgen_name(\"ms_double4_dot\") func double4dot(_ a: SIMD4<Double>, _ b: SIMD4<Double>) -> Double\n"
    "@_silgen_name(\"ms_double4_length\") func double4length(_ a: SIMD4<Double>) -> Double\n"
    "@_silgen_name(\"ms_double4_normalize\") func double4normalize(_ a: SIMD4<Double>) -> SIMD4<Double>\n"
    "@_silgen_name(\"ms_double4_clamp\") func double4clamp(_ a: SIMD4<Double>, _ b: SIMD4<Double>, _ c: SIMD4<Double>) -> SIMD4<Double>\n"
    "@_silgen_name(\"ms_double4_lerp\") func double4lerp(_ a: SIMD4<Double>, _ b: SIMD4<Double>, _ c: Double) -> SIMD4<Double>\n"
    "@_silgen_name(\"ms_double4_mix\") func double4mix(_ a: SIMD4<Double>, _ b: SIMD4<Double>, _ c: SIMD4<Double>) -> SIMD4<Double>\n";

static const char simd_tests[] =
    "private func checkSIMD<V: SIMD>(_ vector: V.Type,\n"
    "    _ dot: (V, V) -> V.Scalar, _ length: (V) -> V.Scalar, _ norm: (V) -> V,\n"
    "    _ clamp: (V, V, V) -> V, _ lerp: (V, V, V.Scalar) -> V, _ mix: (V, V, V) -> V,\n"
    "    _ refDot: (V, V) -> V.Scalar, _ refLength: (V) -> V.Scalar, _ refNorm: (V) -> V,\n"
    "    _ refClamp: (V, V, V) -> V, _ refMix: (V, V, V) -> V,\n"
    "    _ cross: ((V, V) -> V)? = nil, _ refCross: ((V, V) -> V)? = nil\n"
    ") where V.Scalar: BinaryFloatingPoint {\n"
    "    typealias S = V.Scalar\n"
    "    func same(_ x: S, _ y: S) {\n"
    "        precondition((x == y && x.sign == y.sign) || (x.isNaN && y.isNaN))\n"
    "    }\n"
    "    func match(_ a: V, _ b: V) {\n"
    "        for j in 0..<V.scalarCount { same(a[j], b[j]) }\n"
    "    }\n"
    "    let inputs: [S] = [0, -0.0, -11, 0.25, 7, -1.5, .nan, .infinity, -.infinity,\n"
    "                       .leastNormalMagnitude, .greatestFiniteMagnitude]\n"
    "    // Exercise positive and negative zeros, underflow and overflow in\n"
    "    // the norm, and exceptional values in just one component.\n"
    "    for i in -64...64 {\n"
    "        var a = V(), b = V(), weights = V()\n"
    "        for j in 0..<V.scalarCount {\n"
    "            a[j] = S(i + 17*j) / 7\n"
    "            b[j] = S(3*i - 11*j + 2) / 13\n"
    "            weights[j] = S((i + 3*j) % 11) / 5\n"
    "        }\n"
    "        if inputs.indices.contains(i) {\n"
    "            a[0] = inputs[i]\n"
    "            if i == 0 || i == 9 { a = V(repeating: inputs[i]) }\n"
    "        }\n"
    "        same(dot(a,b), refDot(a,b))\n"
    "        same(length(a), refLength(a))\n"
    "        match(norm(a), refNorm(a))\n"
    "        let lo = V(repeating: -2), hi = V(repeating: 3)\n"
    "        match(clamp(a,lo,hi), refClamp(a,lo,hi))\n"
    "        match(clamp(b,a,weights), refClamp(b,a,weights))\n"
    "        match(lerp(a,b,weights[0]), refMix(a,b,V(repeating: weights[0])))\n"
    "        match(mix(a,b,weights), refMix(a,b,weights))\n"
    "        if let cross, let refCross { match(cross(a,b), refCross(a,b)) }\n"
    "    }\n"
    "}\n"
    "\n"
    "func testSIMD() {\n"
    "    // A 3-vector's spare lane is not part of the reduction.\n"
    "    let f = unsafeBitCast(SIMD4<Float>(1, 2, 3, .nan), to: SIMD3<Float>.self)\n"
    "    let d = unsafeBitCast(SIMD4<Double>(1, 2, 3, .nan), to: SIMD3<Double>.self)\n"
    "    precondition(float3dot(f,f) == 14 && double3dot(d,d) == 14)\n"
    "    precondition(float3cross(f,f) == .zero && double3cross(d,d) == .zero)\n"
    "    checkSIMD(SIMD2<Float>.self, float2dot, float2length, float2normalize,\n"
    "              float2clamp, float2lerp, float2mix,\n"
    "              simd_dot, simd_length, simd_normalize, simd_clamp, simd_mix)\n"
    "    checkSIMD(SIMD3<Float>.self, float3dot, float3length, float3normalize,\n"
    "              float3clamp, float3lerp, float3mix,\n"
    "              simd_dot, simd_length, simd_normalize, simd_clamp, simd_mix, float3cross, simd_cross)\n"
    "    checkSIMD(SIMD4<Float>.self, float4dot, float4length, float4normalize,\n"
    "              float4clamp, float4lerp, float4mix,\n"
    "              simd_dot, simd_length, simd_normalize, simd_clamp, simd_mix)\n"
    "    checkSIMD(SIMD2<Double>.self, double2dot, double2length, double2normalize,\n"
    "              double2clamp, double2lerp, double2mix,\n"
    "              simd_dot, simd_length, simd_normalize, simd_clamp, simd_mix)\n"
    "    checkSIMD(SIMD3<Double>.self, double3dot, double3length, double3normalize,\n"
    "              double3clamp, double3lerp, double3mix,\n"
    "              simd_dot, simd_length, simd_normalize, simd_clamp, simd_mix, double3cross, simd_cross)\n"
    "    checkSIMD(SIMD4<Double>.self, double4dot, double4length, double4normalize,\n"
    "              double4clamp, double4lerp, double4mix,\n"
    "              simd_dot, simd_length, simd_normalize, simd_clamp, simd_mix)\n"
    "}\n";

static const char planar_checks[] =
    "@_silgen_name(\"ms_float2_cross\") func float2cross(_ a: SIMD2<Float>, _ b: SIMD2<Float>) -> SIMD3<Float>\n"
    "@_silgen_name(\"ms_double2_cross\") func double2cross(_ a: SIMD2<Double>, _ b: SIMD2<Double>) -> SIMD3<Double>\n"
    "\n"
    "func testPlanarCross() {\n"
    "    for i in -20...20 {\n"
    "        let x = Float(i) / 3\n"
    "        let a = SIMD2(x, x + 1), b = SIMD2(-x * 2, x - 1)\n"
    "        let f = float2cross(a, b)\n"
    "        precondition(f.x == 0 && f.y == 0 && f.z.bitPattern == simd_cross(a, b).z.bitPattern)\n"
    "        let u = SIMD2<Double>(a), v = SIMD2<Double>(b)\n"
    "        let d = double2cross(u, v)\n"
    "        precondition(d.x == 0 && d.y == 0 && d.z.bitPattern == simd_cross(u, v).z.bitPattern)\n"
    "    }\n"
    "}\n";

/* Decimal tests. */

static const char decimal_tests[] =
    "@_silgen_name(\"ms_decimal_add\") func ms_decimal_add(_ a: Decimal, _ b: Decimal) -> Decimal\n"
    "@_silgen_name(\"ms_decimal_sub\") func ms_decimal_sub(_ a: Decimal, _ b: Decimal) -> Decimal\n"
    "@_silgen_name(\"ms_decimal_mul\") func ms_decimal_mul(_ a: Decimal, _ b: Decimal) -> Decimal\n"
    "@_silgen_name(\"ms_decimal_div\") func ms_decimal_div(_ a: Decimal, _ b: Decimal) -> Decimal\n"
    "@_silgen_name(\"ms_decimal_compare\") func ms_decimal_compare(_ a: Decimal, _ b: Decimal) -> ComparisonResult\n"
    "@_silgen_name(\"ms_decimal_from_string\") func ms_decimal_from_string(_ s: String) -> Decimal?\n"
    "@_silgen_name(\"ms_decimal_to_string\") func ms_decimal_to_string(_ x: Decimal) -> String\n"
    "@_silgen_name(\"ms_decimal_round\") func ms_decimal_round(_ x: Decimal, _ places: Int, _ mode: Decimal.RoundingMode) -> Decimal\n"
    "@_silgen_name(\"ms_calendar_start_of_day\") func ms_calendar_start_of_day(_ c: Calendar, _ d: Date) -> Date\n"
    "@_silgen_name(\"ms_calendar_same_day\") func ms_calendar_same_day(_ c: Calendar, _ a: Date, _ b: Date) -> Bool\n"
    "@_silgen_name(\"ms_calendar_component\") func ms_calendar_component(_ c: Calendar, _ key: Calendar.Component, _ d: Date) -> Int\n"
    "@_silgen_name(\"ms_calendar_add\") func ms_calendar_add(_ c: Calendar, _ key: Calendar.Component, _ n: Int, _ d: Date) -> Date?\n"
    "func testDecimal() {\n"
    "    var nan = Decimal.nan, zero = Decimal.zero\n"
    "    precondition(ms_decimal_compare(nan, zero) == NSDecimalCompare(&nan, &zero))\n"
    "    precondition(ms_decimal_to_string(nan) == nan.description)\n"
    "    precondition(ms_decimal_div(Decimal(5), zero).isNaN)\n"
    "    let samples = [\"0\", \"-0.00011\", \"999.995\", \"2.5\", \"-3.5\", \"1e-22\",\n"
    "                   \"12345678901234567890123456789012345678\", \"\", \"not a number\",\n"
    "                   \"-1234567890123456789.\" + String(repeating: \"1\", count: 12)]\n"
    "    for text in samples {\n"
    "        let parsed = ms_decimal_from_string(text)\n"
    "        precondition(parsed == Decimal(string: text))\n"
    "        guard let x = parsed else { continue }\n"
    "        precondition(ms_decimal_to_string(x) == x.description)\n"
    "        for y in [Decimal(-3), x, Decimal(7)] {\n"
    "            precondition(ms_decimal_add(x, y) == x + y)\n"
    "            precondition(ms_decimal_sub(x, y) == x - y)\n"
    "            precondition(ms_decimal_mul(x, y) == x * y)\n"
    "            if y != 0 { precondition(ms_decimal_div(x, y) == x / y) }\n"
    "            var a = x, b = y\n"
    "            precondition(ms_decimal_compare(x, y) == NSDecimalCompare(&a, &b))\n"
    "        }\n"
    "        for mode: Decimal.RoundingMode in [.plain, .down, .up, .bankers] {\n"
    "            for scale in [-2, 0, 2, 6] {\n"
    "                var expected = Decimal(), input = x\n"
    "                NSDecimalRound(&expected, &input, scale, mode)\n"
    "                precondition(ms_decimal_round(x, scale, mode) == expected)\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    for zone in [TimeZone(secondsFromGMT: 20700)!, TimeZone(identifier: \"America/New_York\")!] {\n"
    "        for id: Calendar.Identifier in [.gregorian, .iso8601, .hebrew] {\n"
    "            var c = Calendar(identifier: id)\n"
    "            c.timeZone = zone\n"
    "            for time in [-1.5, 951782400, 1710052200, 1730611800] {\n"
    "                let d = Date(timeIntervalSince1970: time)\n"
    "                precondition(ms_calendar_start_of_day(c, d) == c.startOfDay(for: d))\n"
    "                for offset in [60.0, 86400.0] {\n"
    "                    let t = d.addingTimeInterval(offset)\n"
    "                    precondition(ms_calendar_same_day(c, d, t) == c.isDate(d, inSameDayAs: t))\n"
    "                }\n"
    "                for k: Calendar.Component in [.year, .month, .day, .hour, .minute, .second] {\n"
    "                    precondition(ms_calendar_component(c, k, d) == c.component(k, from: d))\n"
    "                    for n in [-1, 2] {\n"
    "                        precondition(ms_calendar_add(c, k, n, d) == c.date(byAdding: k, value: n, to: d))\n"
    "                    }\n"
    "                }\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "}\n";

/* Scalar tests. */
static const char scalar_checks[] =
    "private func checkScalar<T: BinaryFloatingPoint, U: FixedWidthInteger>(\n"
    "    _ values: [T], _ reference: (T) -> U,\n"
    "    _ nearest: (T) -> T, _ down: (T) -> T, _ up: (T) -> T, _ trunc: (T) -> T,\n"
    "    _ absolute: (T) -> T, _ minimum: (T,T) -> T, _ maximum: (T,T) -> T,\n"
    "    _ clamp: (T,T,T) -> T, _ nan: (T) -> Bool, _ infinite: (T) -> Bool,\n"
    "    _ finite: (T) -> Bool, _ lerp: (T,T,T) -> T, _ bits: (T) -> U,\n"
    "    _ fromBits: (U) -> T, _ ties: (T) -> T, _ root: (T) -> T\n"
    ") {\n"
    "    func same(_ x: T, _ y: T) -> Bool {\n"
    "        reference(x) == reference(y) || (x.isNaN && y.isNaN)\n"
    "    }\n"
    "    for x in values {\n"
    "        precondition(bits(x) == reference(x))\n"
    "        precondition(reference(fromBits(reference(x))) == reference(x))\n"
    "        precondition(nan(x) == x.isNaN && infinite(x) == x.isInfinite && finite(x) == x.isFinite)\n"
    "        precondition(same(nearest(x), x.rounded()))\n"
    "        precondition(same(down(x), x.rounded(.down)) && same(up(x), x.rounded(.up)))\n"
    "        precondition(same(trunc(x), x.rounded(.towardZero)))\n"
    "        precondition(same(ties(x), x.rounded(.toNearestOrEven)))\n"
    "        precondition(same(root(x), x.squareRoot()) && same(absolute(x), abs(x)))\n"
    "        for y in values {\n"
    "            precondition(reference(minimum(x, y)) == reference(min(x, y)))\n"
    "            precondition(reference(maximum(x, y)) == reference(max(x, y)))\n"
    "            let t: T = 0.375\n"
    "            precondition(reference(clamp(x, y, t)) == reference(min(max(x, y), t)))\n"
    "            precondition(same(lerp(x, y, t), x + (y - x) * t))\n"
    "        }\n"
    "    }\n"
    "}\n";

static const char scalar_float[] =
    "@_silgen_name(\"ms_float_rounded\") func smFloatRounded(_ x: Float) -> Float\n"
    "@_silgen_name(\"ms_float_floor\") func smFloatFloor(_ x: Float) -> Float\n"
    "@_silgen_name(\"ms_float_ceil\") func smFloatCeil(_ x: Float) -> Float\n"
    "@_silgen_name(\"ms_float_trunc\") func smFloatTrunc(_ x: Float) -> Float\n"
    "@_silgen_name(\"ms_float_abs\") func smFloatAbs(_ x: Float) -> Float\n"
    "@_silgen_name(\"ms_float_min\") func smFloatMin(_ x: Float, _ y: Float) -> Float\n"
    "@_silgen_name(\"ms_float_max\") func smFloatMax(_ x: Float, _ y: Float) -> Float\n"
    "@_silgen_name(\"ms_float_clamp\") func smFloatClamp(_ x: Float, _ y: Float, _ z: Float) -> Float\n"
    "@_silgen_name(\"ms_float_is_nan\") func smFloatIsNan(_ x: Float) -> Bool\n"
    "@_silgen_name(\"ms_float_is_infinite\") func smFloatIsInfinite(_ x: Float) -> Bool\n"
    "@_silgen_name(\"ms_float_is_finite\") func smFloatIsFinite(_ x: Float) -> Bool\n"
    "@_silgen_name(\"ms_float_lerp\") func smFloatLerp(_ x: Float, _ y: Float, _ z: Float) -> Float\n"
    "@_silgen_name(\"ms_float_bit_pattern\") func smFloatBitPattern(_ x: Float) -> UInt32\n"
    "@_silgen_name(\"ms_float_from_bits\") func smFloatFromBits(_ x: UInt32) -> Float\n"
    "@_silgen_name(\"ms_float_ties_even\") func smFloatTiesEven(_ x: Float) -> Float\n"
    "@_silgen_name(\"ms_float_sqrt\") func smFloatSqrt(_ x: Float) -> Float\n"
    "\n"
    "func checkFloat() {\n"
    "    let values: [Float] = [-.infinity, -.greatestFiniteMagnitude, -2.5, -1.5, -0.5,\n"
    "        -0.0, 0.0, .leastNonzeroMagnitude, .leastNormalMagnitude, 0.5, 1.5, 2.5,\n"
    "        .greatestFiniteMagnitude, .infinity, .nan, .signalingNaN, Float(bitPattern: 0xffc01234)]\n"
    "    checkScalar(values, { $0.bitPattern },\n"
    "        smFloatRounded, smFloatFloor, smFloatCeil, smFloatTrunc,\n"
    "        smFloatAbs, smFloatMin, smFloatMax, smFloatClamp,\n"
    "        smFloatIsNan, smFloatIsInfinite, smFloatIsFinite, smFloatLerp,\n"
    "        smFloatBitPattern, smFloatFromBits, smFloatTiesEven, smFloatSqrt)\n"
    "}\n";

static const char scalar_double[] =
    "@_silgen_name(\"ms_double_rounded\") func smDoubleRounded(_ x: Double) -> Double\n"
    "@_silgen_name(\"ms_double_floor\") func smDoubleFloor(_ x: Double) -> Double\n"
    "@_silgen_name(\"ms_double_ceil\") func smDoubleCeil(_ x: Double) -> Double\n"
    "@_silgen_name(\"ms_double_trunc\") func smDoubleTrunc(_ x: Double) -> Double\n"
    "@_silgen_name(\"ms_double_abs\") func smDoubleAbs(_ x: Double) -> Double\n"
    "@_silgen_name(\"ms_double_min\") func smDoubleMin(_ x: Double, _ y: Double) -> Double\n"
    "@_silgen_name(\"ms_double_max\") func smDoubleMax(_ x: Double, _ y: Double) -> Double\n"
    "@_silgen_name(\"ms_double_clamp\") func smDoubleClamp(_ x: Double, _ y: Double, _ z: Double) -> Double\n"
    "@_silgen_name(\"ms_double_is_nan\") func smDoubleIsNan(_ x: Double) -> Bool\n"
    "@_silgen_name(\"ms_double_is_infinite\") func smDoubleIsInfinite(_ x: Double) -> Bool\n"
    "@_silgen_name(\"ms_double_is_finite\") func smDoubleIsFinite(_ x: Double) -> Bool\n"
    "@_silgen_name(\"ms_double_lerp\") func smDoubleLerp(_ x: Double, _ y: Double, _ z: Double) -> Double\n"
    "@_silgen_name(\"ms_double_bit_pattern\") func smDoubleBitPattern(_ x: Double) -> UInt64\n"
    "@_silgen_name(\"ms_double_from_bits\") func smDoubleFromBits(_ x: UInt64) -> Double\n"
    "@_silgen_name(\"ms_double_ties_even\") func smDoubleTiesEven(_ x: Double) -> Double\n"
    "@_silgen_name(\"ms_double_sqrt\") func smDoubleSqrt(_ x: Double) -> Double\n"
    "\n"
    "func checkDouble() {\n"
    "    let values: [Double] = [-.infinity, -.greatestFiniteMagnitude, -2.5, -1.5, -0.5,\n"
    "        -0.0, 0.0, .leastNonzeroMagnitude, .leastNormalMagnitude, 0.5, 1.5, 2.5,\n"
    "        .greatestFiniteMagnitude, .infinity, .nan, .signalingNaN, Double(bitPattern: 0xfff8000000001234)]\n"
    "    checkScalar(values, { $0.bitPattern },\n"
    "        smDoubleRounded, smDoubleFloor, smDoubleCeil, smDoubleTrunc,\n"
    "        smDoubleAbs, smDoubleMin, smDoubleMax, smDoubleClamp,\n"
    "        smDoubleIsNan, smDoubleIsInfinite, smDoubleIsFinite, smDoubleLerp,\n"
    "        smDoubleBitPattern, smDoubleFromBits, smDoubleTiesEven, smDoubleSqrt)\n"
    "}\n";

static const char scalar_cgfloat[] =
    "@_silgen_name(\"ms_cgfloat_rounded\") func smCGFloatRounded(_ x: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_floor\") func smCGFloatFloor(_ x: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_ceil\") func smCGFloatCeil(_ x: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_trunc\") func smCGFloatTrunc(_ x: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_abs\") func smCGFloatAbs(_ x: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_min\") func smCGFloatMin(_ x: CGFloat, _ y: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_max\") func smCGFloatMax(_ x: CGFloat, _ y: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_clamp\") func smCGFloatClamp(_ x: CGFloat, _ y: CGFloat, _ z: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_is_nan\") func smCGFloatIsNan(_ x: CGFloat) -> Bool\n"
    "@_silgen_name(\"ms_cgfloat_is_infinite\") func smCGFloatIsInfinite(_ x: CGFloat) -> Bool\n"
    "@_silgen_name(\"ms_cgfloat_is_finite\") func smCGFloatIsFinite(_ x: CGFloat) -> Bool\n"
    "@_silgen_name(\"ms_cgfloat_lerp\") func smCGFloatLerp(_ x: CGFloat, _ y: CGFloat, _ z: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_bit_pattern\") func smCGFloatBitPattern(_ x: CGFloat) -> UInt\n"
    "@_silgen_name(\"ms_cgfloat_from_bits\") func smCGFloatFromBits(_ x: UInt) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_ties_even\") func smCGFloatTiesEven(_ x: CGFloat) -> CGFloat\n"
    "@_silgen_name(\"ms_cgfloat_sqrt\") func smCGFloatSqrt(_ x: CGFloat) -> CGFloat\n"
    "\n"
    "func checkCGFloat() {\n"
    "    let values: [CGFloat] = [-.infinity, -.greatestFiniteMagnitude, -2.5, -1.5, -0.5,\n"
    "        -0.0, 0.0, .leastNonzeroMagnitude, .leastNormalMagnitude, 0.5, 1.5, 2.5,\n"
    "        .greatestFiniteMagnitude, .infinity, .nan, .signalingNaN, CGFloat(bitPattern: 0xfff8000000001234)]\n"
    "    checkScalar(values, { $0.bitPattern },\n"
    "        smCGFloatRounded, smCGFloatFloor, smCGFloatCeil, smCGFloatTrunc,\n"
    "        smCGFloatAbs, smCGFloatMin, smCGFloatMax, smCGFloatClamp,\n"
    "        smCGFloatIsNan, smCGFloatIsInfinite, smCGFloatIsFinite, smCGFloatLerp,\n"
    "        smCGFloatBitPattern, smCGFloatFromBits, smCGFloatTiesEven, smCGFloatSqrt)\n"
    "}\n";

static const char scalar_tests[] =
    "func testScalar() {\n"
    "    checkFloat()\n"
    "    checkDouble()\n"
    "    checkCGFloat()\n"
    "}\n";

/* Data tests. */
static const char data_tests[] =
    "@_silgen_name(\"ms_data_sha256\") func digest(_ d: Data) -> Data\n"
    "@_silgen_name(\"ms_data_base64\") func encode64(_ d: Data) -> String\n"
    "@_silgen_name(\"ms_data_unbase64\") func decode64(_ s: String) -> Data?\n"
    "@_silgen_name(\"ms_data_hex\") func encodeHex(_ d: Data) -> String\n"
    "@_silgen_name(\"ms_data_unhex\") func decodeHex(_ s: String) -> Data?\n"
    "\n"
    "func testData() {\n"
    "    precondition(encodeHex(digest(Data())) ==\n"
    "        \"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\")\n"
    "    precondition(encodeHex(digest(Data(\"abc\".utf8))) ==\n"
    "        \"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\")\n"
    "    let digits = Array(\"0123456789abcdef\".utf8)\n"
    "    let src = Data((0..<65539).map { UInt8(truncatingIfNeeded: $0) })\n"
    "    for count in [0, 1, 2, 3, 8, 13, 14, 15, 16, 17, 55, 56, 63, 64, 65, 127, 256, 4097, 65536] {\n"
    "        let data = src[3..<(count+3)]\n"
    "        for d in [data, Data(data)] {\n"
    "            let expected = String(decoding: d.flatMap { [digits[Int($0 >> 4)], digits[Int($0 & 15)]] }, as: UTF8.self)\n"
    "            precondition(encodeHex(d) == expected)\n"
    "            precondition(decodeHex(expected) == d && decodeHex(expected.uppercased()) == d)\n"
    "            precondition(encode64(d) == d.base64EncodedString())\n"
    "            precondition(decode64(encode64(d)) == d)\n"
    "            precondition(digest(d) == Data(SHA256.hash(data: d)))\n"
    "        }\n"
    "    }\n"
    "    for bad in [\"0\", \"zzz\", \"0g\", \"g0\", \"ab 0\", \"-1\", \"00\\n0\", \"12:3\", \"🐇\", \"a\\0\", \"a㐀\", \"00éz\", \"ＦＦ\"] {\n"
    "        precondition(decodeHex(bad) == nil)\n"
    "        precondition(decode64(bad) == Data(base64Encoded: bad))\n"
    "    }\n"
    "    precondition(decodeHex(\"aBcDeF\") == Data([0xab, 0xcd, 0xef]))\n"
    "    let million = Data(repeating: 97, count: 1_000_000)\n"
    "    precondition(encodeHex(digest(million)) ==\n"
    "        \"cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0\")\n"
    "}\n";

/* Driver. */
static void test_preflight(void) {
    MeBuilder obj;
    me_init(&obj);
    int text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    me_def_here(&obj, "_ms_data_unhex", text, true, false, false);
    assert(!ms_emit_all(&obj, text, "_ms_"));
    assert(!obj.secs[text].len && obj.nsyms == 1);
    int empty = me_sec(&obj, "__DATA", "__bss", 3, S_ZEROFILL);
    assert(!ms_emit_all(&obj, empty, "_ms_"));
    assert(!ms_emit(&obj, empty, "_ms_point_apply", MS_POINT_APPLY));
    assert(!obj.secs[empty].len && obj.nsyms == 1);
    me_free(&obj);
}

/* Compile this file with compiler/math_simd_emit.c, then run on arm64.
 * --emit-only leaves the object and Swift client in the build directory. */
int main(int argc, char **argv) {
    test_preflight();
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "math_simd.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    MeBuilder obj;
    me_init(&obj);
    obj.subsections_via_symbols = true;
    int text = me_sec(&obj, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(!ms_emit(NULL, text, "_bad", MS_POINT_APPLY));
    assert(!ms_emit(&obj, -1, "_bad", MS_POINT_APPLY));
    assert(!ms_emit(&obj, text, "_bad", MS_COUNT));
    assert(!ms_emit(&obj, text, "", MS_POINT_APPLY));
    assert(!ms_name((MsOp)-1) && !ms_name(MS_COUNT));
    assert(!obj.secs[text].len && !obj.nsyms);
    me_undef(&obj, "_ms_point_apply");
    assert(ms_emit_all(&obj, text, "_ms_"));
    assert(obj.noptions == 4);
    size_t size = obj.secs[text].len;
    assert(size && !ms_emit_all(&obj, text, "_ms_"));
    assert(!ms_emit(&obj, text, "_ms_point_apply", MS_POINT_APPLY));
    assert(obj.secs[text].len == size);
    for (int op = 0; op < MS_COUNT; ++op) {
        char name[128];
        int n = snprintf(name, sizeof(name), "_ms_%s", ms_name((MsOp)op));
        assert(n > 0 && (size_t)n < sizeof(name));
        int idx = me_find_sym(&obj, name);
        assert(idx >= 0 && obj.syms[idx].is_ext && obj.syms[idx].sec_idx == text);
        assert(obj.syms[idx].sec_off < size && !(obj.syms[idx].sec_off & 3));
    }
    assert(me_write_obj(&obj, "Helpers.o", 0x000e0000, 0x001b0000));
    me_free(&obj);
    FILE *f = fopen("Client.swift", "w");
    assert(f && fputs("import Foundation\nimport CoreGraphics\nimport simd\nimport CryptoKit\n", f) >= 0);
    const char *parts[] = {
        geometry_tests, geometry_checks, simd_float, simd_double,
        simd_tests, planar_checks, decimal_tests, scalar_checks,
        scalar_float, scalar_double, scalar_cgfloat, scalar_tests,
        data_tests
    };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        assert(fputs(parts[i], f) >= 0 && fputc('\n', f) != EOF);
    }
    assert(fputs("@main struct Client {\n"
                 "    static func main() {\n"
                 "        autoreleasepool {\n"
                 "            testGeometry()\n"
                 "            testSIMD()\n"
                 "            testPlanarCross()\n"
                 "            testDecimal()\n"
                 "            testScalar()\n"
                 "            testData()\n"
                 "        }\n"
                 "        print(\"math_simd differential tests passed\")\n"
                 "    }\n"
                 "}\n", f) >= 0 && fclose(f) == 0);
    printf("emitted %d native helpers (%zu bytes)\n", MS_COUNT, size);
    if (emit_only) return 0;
    assert(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                  "Client.swift Helpers.o -o client") == 0);
    assert(system("timeout 5 ./client") == 0);
    assert(!remove("Helpers.o") && !remove("Client.swift") && !remove("client"));
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}

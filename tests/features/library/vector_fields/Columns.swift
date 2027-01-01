import simd

func diagonal(_ v: SIMD3<Float>) -> simd_float3x3 {
    simd_float3x3(diagonal: v)
}

func shifted(_ m: simd_float3x3, _ v: SIMD3<Float>) -> SIMD3<Float> {
    m.columns.1 + v
}

func reversed(_ m: simd_float2x3) -> simd_float2x3 {
    simd_float2x3(columns: (m.columns.1, m.columns.0))
}

func second(_ m: simd_double2x3) -> SIMD3<Double> {
    m.columns.1
}

func last(_ m: simd_half2x3) -> SIMD3<Float16> {
    m.columns.1
}

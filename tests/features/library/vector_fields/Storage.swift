import simd

struct Triple {
    let values: (SIMD3<Float>, SIMD3<Float>, SIMD3<Float>)
}

func swapped(_ group: Triple) -> Triple {
    Triple(values: (group.values.2, group.values.1, group.values.0))
}

func first(_ m: simd_float3x4) -> SIMD4<Float> {
    m.columns.0
}

func transform(_ v: SIMD3<Float>) -> SIMD3<Float> {
    shifted(diagonal(v), v)
}

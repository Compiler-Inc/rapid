import simd

struct Camera {
    var turn: simd_quatf
    var place: SIMD3<Float>
    var zoom: Float
}

struct Frame {
    var world: simd_float4x4
    var name: String
    var normal: simd_float3x3?
}

final class Scene {
    var camera: Camera?
    var frames: [Frame] = []
    var view = simd_double4x4(1)
}

func moved(_ x: Float, _ y: Float, _ z: Float) -> simd_float4x4 {
    var m = matrix_identity_float4x4
    m.columns.3 = SIMD4(x, y, z, 1)
    return m
}

func apply(_ m: simd_float4x4, _ v: SIMD4<Float>) -> SIMD4<Float> {
    m.columns.0 * v.x + m.columns.1 * v.y + m.columns.2 * v.z + m.columns.3 * v.w
}

func same(_ q: simd_quatf) -> simd_quatf { q }

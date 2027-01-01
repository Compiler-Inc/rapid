import simd

struct Corner {
    var at: SIMD2<Float>
    var name: String
}

struct Box {
    var low: SIMD3<Float>
    var high: SIMD3<Float>
    var color: SIMD4<Float>
    var visible: Bool
}

final class Path {
    var corners: [Corner] = []
    var center = SIMD3<Double>(1, 2, 3)
    var last: SIMD2<Float>?
    func add(_ x: Float, _ y: Float) {
        let point = SIMD2<Float>(x, y)
        corners.append(Corner(at: point, name: "c\(corners.count)"))
        last = point
    }
}

nonisolated(unsafe) var origin = SIMD2<Float>(0.5, 1.5)

func sum(_ a: SIMD3<Float>, _ b: SIMD3<Float>) -> SIMD3<Float> { a + b }

func middle(_ b: Box) -> SIMD3<Float> { (b.low + b.high) * 0.5 }

func scaled(_ v: SIMD4<Float>, by f: Float) -> SIMD4<Float> { v * f }

func pair(_ v: SIMD2<Float>) -> (Float, Float) { (v.x, v.y) }

func apply(_ v: SIMD4<Float>, _ f: (SIMD4<Float>) -> SIMD4<Float>) -> SIMD4<Float> { f(v) }

func longest(_ all: [SIMD2<Int32>]) -> Int32 {
    var best: Int32 = 0
    for v in all where v.x + v.y > best { best = v.x + v.y }
    return best
}

import VectorFields

func layoutOf<T>(_ type: T.Type) -> String {
    "\(MemoryLayout<T>.size) \(MemoryLayout<T>.stride) \(MemoryLayout<T>.alignment)"
}

func showVectors() {
    let lit = SampleVertex(position: .init(10, 20), color: .init(1, 0, 0, 1))
    let fromC = make_sample_vertex()
    print(layoutOf(SampleVertex.self))
    print(layoutOf(PackedVectors.self))
    print(lit.position.x, lit.position.y, lit.color.x, lit.color.w)
    print(fromC.position.x, fromC.position.y, fromC.color.x, fromC.color.y, fromC.color.z, fromC.color.w)
    let p = PackedVectors(
        a: Vec2F(1, 2),
        b: Vec3F(3, 4, 5),
        c: Vec4F(6, 7, 8, 9),
        d: Vec4I(10, 11, 12, 13),
        e: Vec2D(14, 15),
        f: Vec32C(repeating: 1)
    )
    print(p.a.x, p.b.z, p.c.w, p.d.y, p.e.x, p.f[31])
}

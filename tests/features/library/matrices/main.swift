import simd

let scene = Scene()
print(scene.camera == nil)
scene.camera = Camera(turn: simd_quatf(ix: 0, iy: 0, iz: 1, r: 0), place: SIMD3(1, 2, 3), zoom: 2)
scene.frames.append(Frame(world: moved(5, 6, 7), name: "first", normal: nil))
scene.frames.append(Frame(world: matrix_identity_float4x4, name: "second", normal: matrix_identity_float3x3))
if let c = scene.camera { print(same(c.turn).vector, c.place, c.zoom) }
for f in scene.frames { print(f.name, f.world.columns.3, f.normal == nil) }
print(apply(scene.frames[0].world, SIMD4(1, 1, 1, 1)))
print(scene.view.columns.0, scene.view.columns.3.w)
print(MemoryLayout<Camera>.size, MemoryLayout<Camera?>.size, MemoryLayout<Frame>.size, MemoryLayout<simd_quatf>.size,
      MemoryLayout<simd_float4x4>.stride, MemoryLayout<simd_float3x3?>.size)
scene.camera = nil
print(scene.camera == nil)

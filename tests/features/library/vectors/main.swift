import simd

let box = Box(low: SIMD3(0, 1, 2), high: SIMD3(4, 5, 6), color: SIMD4(1, 0.5, 0.25, 1), visible: true)
print(middle(box), sum(box.low, box.high), box.visible)
print(scaled(box.color, by: 2), apply(box.color) { $0 + $0 })
print(MemoryLayout<Box>.size, MemoryLayout<Box>.stride, MemoryLayout<Corner>.size, MemoryLayout<SIMD3<Float>>.size)

let path = Path()
print(path.last == nil, path.center)
path.add(1, 2)
path.add(3, 4)
path.corners[1].at.x = 9
print(path.corners.map { $0.at.x }, path.corners[1].name, path.last!)
path.center.y = 7
print(path.center.y, path.center.x + path.center.z)

origin.x += 1
origin = origin + SIMD2(1, 1)
print(origin, pair(origin))
print(longest([SIMD2(1, 2), SIMD2(5, 6), SIMD2(3, 3)]))
print(origin == SIMD2(2.5, 2.5), box.color[2])

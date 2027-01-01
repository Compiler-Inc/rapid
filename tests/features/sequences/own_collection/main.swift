var ring = Ring(["north", "east", "south", "west"], head: 3)
print(joined(ring), facts(ring))
print(position(ring, of: "west"), position(ring, of: "south"), position(ring, of: "up"))
print(pieces(ring))
let saved = ring
ring.rotate(by: 2)
print(joined(ring), joined(saved))
print(ring.map { $0.count }, ring.indices.count, ring.sorted())
print(facts(Ring([], head: 0)))

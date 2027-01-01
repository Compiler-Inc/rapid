print(await assemble(base: 1.5))
print(await assemble(base: -2))
print(try await codes(3, 5))
do {
    print(try await codes(7, -21))
} catch {
    print("failed \(error)")
}
let bolt = await loadPart("bolt", mass: 0.25, count: 9)
print(bolt.name, bolt.mass, bolt.count)

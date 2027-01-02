struct Scope { let id: Int }
struct World {
    let scopes: [Scope]
    func scope(of i: Int) -> Scope { scopes[i] }
}
func walk(_ f: (Int, String) -> Int?) -> Int? { f(0, "a") }
func test(_ map: [String: Int], _ world: World) -> Int? {
    func closed(of i: Int, building p: String) -> Int? {
        let s = world.scope(of: i)
        return map[p].map { $0 + s.id }
    }
    return walk(map.isEmpty ? { _, _ in nil } : closed)
}
let w = World(scopes: [Scope(id: 2)])
print(test(["a": 1], w) ?? -1)
print(test([:], w) ?? -1)

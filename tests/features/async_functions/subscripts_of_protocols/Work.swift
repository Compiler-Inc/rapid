struct Missing: Error, Equatable { let key: Int }
protocol Source: Sendable {
    var name: String { get async }
    subscript(_ i: Int) -> Int { get async throws }
    subscript(name key: String) -> String { get async }
}
struct Doubles: Source {
    var name: String { get async { await Task.yield(); return "doubles" } }
    subscript(_ i: Int) -> Int { get async throws { await Task.yield(); if i > 3 { throw Missing(key: i) }; return i * 2 } }
    subscript(name key: String) -> String { get async { await Task.yield(); return key + key } }
}
final class Table: Source {
    let rows = [5, 6, 7]
    var name: String { get async { await Task.yield(); return "table \(await self[name: "t"])" } }
    subscript(_ i: Int) -> Int { get async throws { guard rows.indices.contains(i) else { throw Missing(key: i) }; await Task.yield(); return rows[i] } }
    subscript(name key: String) -> String { get async { "<\(key)>" } }
    subscript<T: Sendable>(all value: T) -> [T] { get async { await Task.yield(); return [value, value] } }
}
actor Vault {
    var opened = 0
    subscript(_ i: Int) -> Int { get async { opened += 1; await Task.yield(); return i + opened } }
    subscript(plain i: Int) -> Int { opened * 100 + i }
}

func sum<S: Source>(_ source: S) async -> Int {
    var total = 0
    for i in 0..<5 { total += (try? await source[i]) ?? 1000 }
    return total
}
func lines(_ source: any Source) async -> String {
    let name = await source.name, twice = await source[name: "ab"]
    do { return try await "\(name) \(twice) \(source[1]) \(source[9])" } catch { return "\(name) \(twice) \(error)" }
}
func vault() async -> [Int] {
    let v = Vault()
    let a = await v[1], b = await v[2] + v[3], c = await v[plain: 4]
    return [a, b, c]
}

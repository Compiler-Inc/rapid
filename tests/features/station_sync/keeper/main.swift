import Foundation

print(Snapshot.empty.isEmpty, Snapshot.rich.parts, Snapshot.rich == Snapshot.rich, Snapshot.rich == .empty)
print(Snapshot.rich.night!.dots.map { $0.map(\.rawValue) })
let values = Values.encode(["a": "x", "b": 2.5, "c": true, "d": Date(timeIntervalSince1970: 0.5), "e": [1]])
for key in values.keys.sorted() { print(key, values[key]!) }
print(Values.grouped([(1, "a"), (2, ""), (1, "b")]))
print(Values.frequency(0) == nil, Values.frequency(3) ?? 0)
print(Values.latest([Date(timeIntervalSince1970: 30), .distantPast]).timeIntervalSince1970, Values.latest([]).timeIntervalSince1970)
do { _ = try await Values.guarded { () async throws -> Int in throw CocoaError(.fileNoSuchFile) } } catch { print(error) }
do { _ = try await Values.guarded { () async throws -> Int in throw CocoaError(.fileReadNoSuchFile) } } catch let e as CocoaError { print(e.code.rawValue) }
print(try await Values.guarded { 4 })

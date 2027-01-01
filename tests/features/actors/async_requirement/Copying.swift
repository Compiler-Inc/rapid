func copy(_ keys: [String], from source: any Store, to target: any Store) async -> String {
    var copied = 0
    for key in keys {
        guard let value = await source.value(for: key) else { continue }
        do {
            try await target.save(value * 2, for: key)
            copied += 1
        } catch {
            return "\(target.name) refused: \(error)"
        }
    }
    return "\(source.name) to \(target.name): \(copied) of \(keys.count), now \(await target.count)"
}

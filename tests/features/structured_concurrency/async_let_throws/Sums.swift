func both(_ n: Int) async throws -> (String, Int) {
    async let name = text(n)
    async let area = square(n)
    async let more: Int = { await square(7) }()
    async let less = plainly(n)
    let pair = try await (name, area)
    return (pair.0, pair.1 + (await more) + (try await less))
}

func outcome(_ n: Int) async -> String {
    do {
        let (name, area) = try await both(n)
        return "\(name) \(area)"
    } catch let error as Low {
        return "low \(error.n)"
    } catch {
        return "other"
    }
}

func unused(_ n: Int) async -> String {
    async let name = text(n)
    async let guarded = (try? text(n)) ?? "none"
    if n > 5 { return (try? await name) ?? "?" }
    return await guarded
}

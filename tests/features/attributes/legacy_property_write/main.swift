struct Holder {
    @preconcurrency var metadata: [String: any Sendable] = [:]

    static var values: [String: Any] { ["x": 1] }

    static func copy() -> Int {
        var h = Holder()
        h.metadata = values
        return h.metadata.count
    }
}

print(Holder.copy())

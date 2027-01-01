func coalescing(_ value: Int?) -> String {
    do {
        let found = try value ?? fail("coalescing")
        return "value \(found)"
    } catch {
        return "caught \((error as? Failure)?.name ?? "something else")"
    }
}

func conjunction(_ first: Bool) -> String {
    do {
        let both = try first && failsToTell("conjunction")
        return "value \(both)"
    } catch {
        return "caught \((error as? Failure)?.name ?? "something else")"
    }
}

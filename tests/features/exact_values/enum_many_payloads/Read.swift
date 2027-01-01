func describe(_ e: Event) -> String {
    switch e {
    case .moved(let by): return "moved \(by)"
    case .renamed(let to): return "renamed \(to)"
    case .scaled(let by): return "scaled \(by)"
    case .opened: return "opened"
    case .closed: return "closed"
    case .failed: return "failed"
    }
}

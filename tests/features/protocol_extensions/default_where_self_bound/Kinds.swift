protocol TagKind {}

extension TagKind where Self: RawRepresentable, RawValue == String {
    func render(prefix: Bool = false, suffix: String? = nil) -> String {
        let base = prefix ? "[" + rawValue + "]" : rawValue
        if let suffix { return base + suffix }
        return base
    }
}

enum Badge: String, TagKind {
    case ready = "ready"
    case done = "done"
}

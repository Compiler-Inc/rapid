extension Label: RawRepresentable {
    convenience init?(rawValue: String) {
        guard !rawValue.isEmpty else { return nil }
        self.init(rawValue)
    }
    var rawValue: String { text }
}

extension Position: RawRepresentable {
    init(rawValue: Int) { self.init(offset: rawValue) }
    var rawValue: Int { offset }
}

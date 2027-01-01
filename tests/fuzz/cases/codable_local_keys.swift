// fuzz: error
struct Outer: Codable {
  public func first(_ key: CodingKeys) {
    enum CodingKeys: String, CodingKey {}
    func inner(_ key: CodingKeys) {}
  }
  struct Nested {
    private func second(_ key: CodingKeys) {
      enum CodingKeys: String, CodingKey {}
      func inner(_ key: CodingKeys) {}
    }
  }
}

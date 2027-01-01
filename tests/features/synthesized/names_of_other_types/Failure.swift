struct Failure: Equatable, Hashable, Codable {
    let code: Int
    var retry: Bool = false
}

enum Rank: Int, Codable { case low, high }

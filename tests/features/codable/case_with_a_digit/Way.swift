public enum Way: Codable { case `2nd`(Int), stay }
public func ways() -> [Way] { [.`2nd`(2), .stay] }

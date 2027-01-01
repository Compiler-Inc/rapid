import Foundation
final class Enc14: JSONEncoder, @unchecked Sendable { var mine = 1; var t = "t" }
func valuesTwoFoundationSuper() -> [Any] { [Enc14().mine] }
func typesTwoFoundationSuper() -> [Any.Type] { [Enc14.self] }

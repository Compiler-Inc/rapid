class An { let n: Int; required init(n: Int) { self.n = n }; required init?(text: String) { guard let n = Int(text) else { return nil }; self.n = n }; func say() -> String { "a\(n)" } }
class Bi: An { override func say() -> String { "b\(n)" } }
protocol Makes { associatedtype O: An; var seed: Int { get } }
extension Makes { func make() -> O { O(n: seed) }; func perhaps(_ s: String) -> O? { O(text: s) }; var kind: O.Type { O.self } }
struct Mb: Makes { typealias O = Bi; var seed = 3 }
struct Ma: Makes { typealias O = An; var seed = 4 }

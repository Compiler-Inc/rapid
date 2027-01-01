// Conformances that nobody wrote out, and Codable: the runtime lays out all of these tables.
struct Pair: Equatable, Hashable { var a: Int; var b: String }
enum Plain { case one, two }
enum Loaded: Equatable { case none, some(Int) }
struct Coded: Codable { var x: Int; init(from d: any Decoder) throws { x = 1 }; func encode(to e: any Encoder) throws {} }

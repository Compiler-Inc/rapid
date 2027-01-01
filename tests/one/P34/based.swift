// A base conformance that the runtime lays out: the table has a function that fills it in.
protocol Told: CustomStringConvertible { func tell() }
struct Teller: Told { var description: String { "t" }; func tell() {} }

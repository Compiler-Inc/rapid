func pick(_ v: Int?) -> String { if let v { let t = "got \(v)"; return t }; guard let w = Optional(5) else { return "x" }; return "none \(w)" }
@main struct M { static func main() { print(pick(3)); print(pick(nil)) } }

import Darwin
func pick(_ v: Int?, _ s: String?) -> String { sync(); if let v { let t = "got \(v)"; sync(); return t }; guard let w = s else { sync(); return "x" }; let k: Int?? = .some(nil); sync(); return "none \(w)\(k == nil)" }
@main struct M { static func main() { print(pick(3, nil)); print(pick(nil, nil)); print(pick(nil, "z")) } }

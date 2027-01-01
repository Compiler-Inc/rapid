enum Dir: String, CaseIterable { case up, down; var flipped: Dir { let r: Dir = self == .up ? .down : .up; return r } }
struct Temp { var c: Double; init(c: Double) { self.c = c }
init?(text: String) { guard let v = Double(text) else { return nil }; let k = v; self.init(c: k) } }
@main struct M { static func main() { for d in Dir.allCases { print(d.flipped.rawValue) }; print(Temp(text: "x") == nil, Temp(text: "2")!.c) } }
extension Temp: Equatable {}

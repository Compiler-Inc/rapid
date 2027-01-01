import Foundation
func today(_ s: String) -> String { let parts = s.components(separatedBy: ","); let url = URL(string: "https://example.com/" + parts[0]); let d = Date(timeIntervalSince1970: 0); return "\(url?.path ?? "") \(d.timeIntervalSince1970)" }
@main struct M { static func main() { print(today("a,b")) } }

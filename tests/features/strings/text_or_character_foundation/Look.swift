import Foundation
func look(_ s: String) {
    print(s.contains("yz"), s.contains("y"), s.contains("é"), s.contains("q"), s.contains(""))
    print(s.split(separator: "yz"), s.split(separator: "y"), s.firstIndex(of: "y") != nil, s.starts(with: "xy"), s.first == "x")
}

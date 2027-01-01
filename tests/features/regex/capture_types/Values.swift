func values() {
    if let m = "ab".firstMatch(of: /(a)|(b)/) { print(m.1 as Any, m.2 as Any) }
    if let m = "y".firstMatch(of: /(x)?y/) { print(m.output.1 as Any) }
    if let m = "xyz".firstMatch(of: /(x)((y)(z))/) {
        let (whole, x, yz, y, z) = m.output
        print(whole, x, yz, y, z)
    }
    if let m = "2024-06".wholeMatch(of: /(\d+)-(\d+)/), let year = Int(m.1), let month = Int(m.2) { print(year * 12 + month) }
}

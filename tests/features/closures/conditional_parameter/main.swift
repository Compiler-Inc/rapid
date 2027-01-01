let normalize = { (3...8).contains($0) ? $0 - 2 : $0 }
let adjust = { n in (Int16(1)...Int16(5)).contains(n) ? n : n + 1 }
let offset = { (1.0...2.0).contains($0) ? $0 + 1 : $0 }
print(normalize(5), normalize(12), adjust(9), adjust(5), offset(1.5))

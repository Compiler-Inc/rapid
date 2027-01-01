print(name(.a), name(.b(2)), number(3), number(2), number(0), list(3), list(2), list(0), half(true), half(false))
print((try? risky(true)) as Any, (try? risky(false)) as Any, Kept().word)
let f = { (n: Int) in let q = if n > 1 { n } else { 0 }; return q }
print(f(3), f(1))

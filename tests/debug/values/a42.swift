func nested(_ n: Int) -> Int { func fact(_ k: Int) -> Int { let smaller = k - 1; return k <= 1 ? 1 : k * fact(smaller) }; let base = 2; func plus(_ k: Int) -> Int { let r = k + base; return r }; return plus(fact(n)) }
@main struct M { static func main() { print(nested(4)) } }

struct Mine: Named { var title: String { "mine" }; func part() -> Int { 3 } }
func run() { let m: any Named = Mine(); print(m.title, m.twice) }

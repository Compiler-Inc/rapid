struct Mine: Named { var title: String { "mine" }; func part() -> Row { Row(id: 1, name: "p") } }
func names<T: Named>(_ t: T) -> String { t.twice }
func run() { print(names(Mine()), Mine().part(), Mine().twice) }

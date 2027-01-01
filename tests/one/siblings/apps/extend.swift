extension Row { var both: String { "\(id)\(name)" } }
extension Shape { func twice() -> Int { area() * 2 } }
func run() { print(Row(id: 1, name: "a").both, Shape().twice()) }

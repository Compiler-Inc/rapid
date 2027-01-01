struct T: Codable { let p: Person }
func run() { print(T(p: Person(id: 4, name: "x")).p.name) }

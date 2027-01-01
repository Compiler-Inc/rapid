struct T: Identifiable { let p: Person; var id: Int { p.id } }
func run() { print(T(p: Person(id: 4, name: "x")).id) }

struct T: Equatable { let r: Row }
func run() { print(T(r: Row(id: 1, name: "a")) == T(r: Row(id: 1, name: "a"))) }

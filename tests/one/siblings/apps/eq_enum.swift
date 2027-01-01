struct T: Equatable { let r: Kind }
func run() { print(T(r: .a) == T(r: .b)) }

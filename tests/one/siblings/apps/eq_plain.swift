struct T: Equatable { let r: Plain }
func run() { print(T(r: .one) == T(r: .one)) }

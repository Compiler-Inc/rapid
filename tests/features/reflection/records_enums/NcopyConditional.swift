enum Mb41<T: ~Copyable>: ~Copyable { case y(T), n }
extension Mb41: Copyable where T: Copyable {}
func valuesNcopyConditional() -> [Any] { [Mb41.y(3), Mb41<String>.n] }
func typesNcopyConditional() -> [Any.Type] { [Mb41<Int>.self] }

func lent(_ n: Name) -> Int { call(\.size, n) }
func text() -> (Name) -> String { \.text }
func size() -> (Owner) -> Int { \.name.size }
func boxed<T>(_: T.Type) -> (Box<T>) -> T { \.t }
func all<T>(_: T.Type) -> (Box<T>) -> [T] { \.all }

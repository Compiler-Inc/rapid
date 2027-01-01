func ofBound<T: Tree>(_ kind: T.Type) -> Any.Type { type(of: kind) }
func ofBoundValue<T: Tree>(_ value: T) -> Any.Type { type(of: type(of: value)) }
func ofValue<T>(_ value: T) -> Any.Type { type(of: type(of: value)) }
func ofTree(_ kind: Tree.Type) -> Any.Type { type(of: kind) }
func ofTreeTwice(_ kind: Tree.Type) -> Any.Type { type(of: type(of: kind)) }
func ofField(_ garden: Garden) -> Any.Type { type(of: garden.kind) }
func ofThrice<T>(_ kind: T.Type) -> Any.Type { type(of: type(of: kind)) }
func ofMade() -> Any.Type { type(of: Oak() as Tree) }

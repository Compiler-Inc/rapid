struct S<T> { }; class C<T> {}; enum N { struct S<T> {} }
func ids() -> [ObjectIdentifier] { [ObjectIdentifier(S<Int>.self), ObjectIdentifier(C<S<Int>>.self), ObjectIdentifier(N.S<Int>.self), ObjectIdentifier((Int, S<Int>).self), ObjectIdentifier(((S<Int>) -> Void).self), ObjectIdentifier([C<Int>?].self)] }
func ty<T>(_: T.Type) -> Any.Type { S<C<T>>.self }

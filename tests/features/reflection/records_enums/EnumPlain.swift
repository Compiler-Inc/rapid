enum E28 { case x, y, z }; enum O28 { case only }; enum Never128 {}
func valuesEnumPlain() -> [Any] { [E28.x, E28.z, O28.only] }
func typesEnumPlain() -> [Any.Type] { [E28.self, O28.self, Never128.self] }

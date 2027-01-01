struct N77 {}; protocol Q77 {}; class C77 {}
func valuesMetatypes() -> [Any] { [N77.self, C77.self, Int.self] }
func typesMetatypes() -> [Any.Type] { [(any Q77).Type.self, (any Q77.Type).self, N77.Type.self, N77.Type.Type.self, C77.Type.self, Any.Type.self, AnyObject.Type.self] }

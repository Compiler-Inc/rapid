struct K62: Codable, Hashable { var a = 1; var b: String? = nil }
func valuesTwoDerived() -> [Any] { [K62()] }
func typesTwoDerived() -> [Any.Type] { [K62.self] }

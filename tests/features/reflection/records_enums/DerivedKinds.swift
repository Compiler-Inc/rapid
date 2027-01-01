struct K24: Codable, Hashable { var a = 1; var b: String? = nil }; enum CI24: CaseIterable { case p, q }
func valuesDerivedKinds() -> [Any] { [K24(), CI24.allCases] }
func typesDerivedKinds() -> [Any.Type] { [K24.self, CI24.AllCases.self] }

func table(_ x: [String: AnyHashable]) -> String { "AnyHashable" }
func table(_ x: [String: Any]) -> String { "Any" }
func keyed(_ x: [AnyHashable: Int]) -> String { "AnyHashable" }
func keyed(_ x: [String: Any]) -> String { "String Any" }
func values(_ x: [String: Int?]) -> String { "Int?" }
func values(_ x: [String: Any]) -> String { "Any" }
func pairs(_ x: [String: (any Named)?]) -> String { "Named?" }
func pairs(_ x: [String: any Named]) -> String { "Named" }

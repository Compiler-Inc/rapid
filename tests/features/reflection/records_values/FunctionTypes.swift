class Cl74 {}
func valuesFunctionTypes() -> [Any] { [] }
func typesFunctionTypes() -> [Any.Type] { [(() -> Void).self, ((Int, inout String) async throws -> [Int]?).self, (@Sendable (Int) -> Void).self, (@MainActor () -> Void).self, (@convention(c) (Int) -> Int).self, (@convention(block) () -> Void).self, ((@escaping () -> Void) -> Void).self, ((Cl74) -> Cl74?).self] }

struct F68: ~Copyable { var a = 1; deinit { print("gone") } }; final class H68 { var f = F68(); var o = 2 }
func valuesNcopyDeinit() -> [Any] { _ = H68(); return [] }
func typesNcopyDeinit() -> [Any.Type] { [H68.self] }

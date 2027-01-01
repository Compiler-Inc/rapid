struct F70: ~Copyable { var a = 1; let b = "x" }; final class H70 { var f = F70(); var o = 2 }
func valuesNcopyStruct() -> [Any] { [1] }
func typesNcopyStruct() -> [Any.Type] { [H70.self] }

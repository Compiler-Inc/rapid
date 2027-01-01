@available(macOS 26, *) struct V67<let n: Int> { var a = 1 }
func valuesValueStruct() -> [Any] { if #available(macOS 26, *) { return [V67<3>()] } else { return [] } }
func typesValueStruct() -> [Any.Type] { if #available(macOS 26, *) { return [V67<3>.self, V67<4>.self] } else { return [] } }

struct Big53 { var a = (1, 2, 3, 4, 5, 6, 7, 8); var b = [0]; var s: SIMD4<Float> = [1, 2, 3, 4]; var c: Character = "c"; var u: UInt64 = 1; var h: Int128 = 5 }
func valuesLarge() -> [Any] { [Big53()] }
func typesLarge() -> [Any.Type] { [Big53.self] }

struct Big66 { var a = (1, 2, 3, 4, 5, 6, 7, 8); var s: SIMD4<Float> = SIMD4<Float>(1, 2, 3, 4); var c: Character = "c"; var u: UInt64 = 1 }
func valuesTwoSimd() -> [Any] { [Big66()] }
func typesTwoSimd() -> [Any.Type] { [Big66.self] }

struct N79 { var t = (1, x: "a", 2.5); var o: Int??? = 1; var d = ["k": [1]]; var s: Set<Int> = [3]; var u: () = () }
func valuesStructural() -> [Any] { [N79(), (1, b: "x"), [1, 2] as [Int], Optional<Int>.none as Any] }
func typesStructural() -> [Any.Type] { [(Int, x: String).self, Void.self, [String: Set<Int?>].self, Int???.self, UnsafePointer<N79>.self, (N79, N79, N79, N79).self] }

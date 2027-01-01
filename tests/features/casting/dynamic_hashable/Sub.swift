struct S: Hashable { var a = 1 }; enum E: Int { case a = 1 }
func toH(_ x: Any) -> AnyHashable? { x as? AnyHashable }
func fromH(_ x: AnyHashable) -> Int? { x as? Int }
func fromS(_ x: AnyHashable) -> S? { x as? S }
func up(_ x: S) -> AnyHashable { x }

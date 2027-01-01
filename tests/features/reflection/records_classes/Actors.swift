actor Act1 { var n = 1; let name = "a" }; final class Pl1 { var q = 1 }
func valuesActors() -> [Any] { [Act1()] }
func typesActors() -> [Any.Type] { [Act1.self] }

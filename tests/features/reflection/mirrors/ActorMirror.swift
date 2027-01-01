actor Act1 { var n = 1; let name = "a" }
@MainActor final class MA1 { var q = 1 }
func runActorMirror() { print(Mirror(reflecting: Act1()).children.map { $0.label! }, Act1.self, type(of: Act1()) == Act1.self) ; print(Act1() is any Actor) }

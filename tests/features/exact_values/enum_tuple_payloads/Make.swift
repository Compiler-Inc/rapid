func add(_ a: Int, _ b: Int) -> Step { return .add(a, b) }
func negate(_ n: Int) -> Step { return .negate(n) }
func stop() -> Step { return .stop }

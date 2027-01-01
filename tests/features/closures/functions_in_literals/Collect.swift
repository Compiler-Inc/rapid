func twice(_ f: @escaping (Int) -> Int) -> [(Int) -> Int] { [f, { f(f($0)) }] }
func named(_ f: @escaping () -> String, _ g: @escaping () -> String) -> [String: () -> String] { ["f": f, "g": g] }
func composed(_ steps: [(Int) -> Int]) -> (Int) -> Int {
    steps.reduce({ $0 }) { before, step in { step(before($0)) } }
}
func sendable(_ f: @escaping @Sendable (String) -> Void) -> [@Sendable (String) -> Void] { [f, f] }

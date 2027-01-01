extension Array where Element: Comparable { func largest() -> Element? { var best = first; for e in self { if let b = best, e > b { best = e } }; return best } }
@main struct M { static func main() { print([3, 7, 2].largest() ?? 0) } }

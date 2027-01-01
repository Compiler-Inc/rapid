func find(_ xs: [Int], _ want: (Int) -> Bool) -> Int? { for (i, x) in xs.enumerated() where want(x) { let at = i; return at }; return nil }
@main struct M { static func main() { let t = 5; print(find([1, 5, 7]) { $0 == t } ?? -1) } }

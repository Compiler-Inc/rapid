/// The fault: many tasks change a number that nothing protects.
final class Number: @unchecked Sendable {
    var n = 0
}

@inline(never)
func more(_ x: Number) { x.n += 1 }

func work(disturbed: Bool) async -> String {
    let x = Number()
    let tasks = disturbed ? 8 : 1, each = 200_000
    await withTaskGroup(of: Void.self) { group in
        for _ in 0..<tasks {
            group.addTask { for _ in 0..<each { more(x) } }
        }
    }
    return x.n == tasks * each ? "all counted" : "some lost"
}

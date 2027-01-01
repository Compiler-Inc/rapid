@resultBuilder
struct Sum {
    static func buildBlock(_ parts: Int...) -> Int {
        var sum = 0
        for part in parts { sum += part }
        return sum
    }
}
@Sum func six() -> Int { 1; 2; 3 }

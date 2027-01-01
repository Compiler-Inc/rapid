/// Functions of this module hide the ones of the standard library.
func print(_ value: Int) -> Int { value + 1 }
func min(_ a: Int, _ b: Int) -> Int { a > b ? a : b }
func abs(_ value: Int) -> String { "|\(value)|" }

/// Returns, unlike the function of the standard library.
func fatalError(_ reason: String) -> Int { reason.utf8.count }

func quiet(_ n: Int) -> [Int] {
    var results = [print(n), min(n, 3)]
    if n < 0 {
        let length = fatalError("negative")
        results.append(length)
    }
    results.append(abs(n).utf8.count)
    Swift.print("quiet", Swift.min(n, 3), Swift.abs(n))
    return results
}

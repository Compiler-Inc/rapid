final class Hooks {
    var make: (() -> Int)!
    var show: ((String) -> Void)!
}

func factorial(_ n: Int) -> Int {
    var step: ((Int) -> Int)!
    step = { $0 <= 1 ? 1 : $0 * step($0 - 1) }
    return step(n)
}

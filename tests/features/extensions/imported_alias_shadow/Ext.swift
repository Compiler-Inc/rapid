import BaseKit

public enum Token: Equatable {
    case local(String)
}

public extension TokenList {
    func sumAlpha() -> Int {
        var total = 0
        for item in self {
            if case .alpha(let n) = item { total += n }
        }
        return total
    }
}

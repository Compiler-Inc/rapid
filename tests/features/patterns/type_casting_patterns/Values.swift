func identify(_ value: Any) -> String {
    switch value {
    case 0 as Int:
        return "zero"
    case let n as Int where n < 0:
        return "negative \(n)"
    case let n as Int:
        return "int \(n)"
    case let d as Double:
        return "double \(d)"
    case let s as String:
        return "string \(s)"
    case let (x, y) as (Int, Int):
        return "pair \(x) \(y)"
    case let list as [Int]:
        return "list \(list.count)"
    case let media as Media:
        return describe(media)
    case is Bool:
        return "bool"
    default:
        return "unknown"
    }
}

func totalSeconds(_ library: [Media]) -> Int {
    var total = 0
    for case let song as Song in library {
        total += song.seconds
    }
    return total
}

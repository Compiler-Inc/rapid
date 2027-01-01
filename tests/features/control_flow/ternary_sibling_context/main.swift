enum Part: Equatable {
    case missing
    case loading
    case ready
}

func leftMap(_ found: [Part]) -> [Part] {
    let next = found.contains(.loading) ? found.map { _ in .loading } : found
    return next
}

func rightMap(_ found: [Part]) -> [Part] {
    let next = found.contains(.loading) ? found : found.map { _ in .loading }
    return next
}

func leftParensMap(_ found: [Part]) -> [Part] {
    let next = found.contains(.loading) ? (found.map { _ in .loading }) : found
    return next
}

func leftOptionalMap(_ found: [Part]) -> [Part?] {
    let next = found.contains(.loading) ? found.map { _ in .loading } : found.map { Optional($0) }
    return next
}

print(leftMap([.missing, .loading]) == [.loading, .loading])
print(leftMap([.missing, .ready]) == [.missing, .ready])
print(rightMap([.missing, .loading]) == [.missing, .loading])
print(rightMap([.missing, .ready]) == [.loading, .loading])
print(leftParensMap([.missing, .loading]) == [.loading, .loading])
print(leftOptionalMap([.missing, .loading]).map { $0 == .loading })
print(leftOptionalMap([.missing, .ready]).map { $0 == .ready })

func small(_ count: Int) -> String {
    let result = attempt { () throws(Refusal) -> Int in
        if count > 2 { throw .tooMany(count) }
        return count
    }
    switch result {
    case .success(let value): return "took \(value)"
    case .failure(.tooMany(let count)): return "refused \(count)"
    }
}

func large(_ fails: Bool) -> String {
    let result = attempt { () throws(Report) -> String in
        if fails { throw Report() }
        return "fine"
    }
    switch result {
    case .success(let value): return value
    case .failure(let report): return "\(report.lines) \(report.code) \(report.weight)"
    }
}

func passed() -> Int {
    do {
        return try passOn { () throws(Refusal) -> Int in throw .tooMany(8) }
    } catch {
        switch error { case .tooMany(let count): return count }
    }
}

func check(_ count: Int) throws -> [Int] {
    if count > 2 { throw Refusal.tooMany(count) }
    return Array(repeating: 7, count: count)
}

func anyError(_ count: Int) -> String {
    let result = Result { try check(count) }
    switch result {
    case .success(let list): return "\(list)"
    case .failure(let error): return "\(error)"
    }
}

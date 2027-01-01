import Numbers

func resolve(_ candidate: Int?) -> Int {
    var limit: Int? = candidate
    func add(_ n: Int) -> Int { n - 1 }
    if let limit, limit > Numbers.limit { return add(limit) }
    limit = 3
    return Numbers.add(Numbers.limit)
}

print(resolve(nil), resolve(70))

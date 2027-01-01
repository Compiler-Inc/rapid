func collect(_ xs: [Int?]) -> [Int]? {
    return xs.reduce([], { (acc: [Int]?, item: Int?) -> [Int]? in
        acc.flatMap { (list: [Int]) -> [Int]? in item.map { list + [$0] } }
    })
}
print(collect([1, 2, 3]) ?? [])
print(collect([1, nil, 3]) ?? [-1])

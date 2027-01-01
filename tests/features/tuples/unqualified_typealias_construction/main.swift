typealias TopPair = (left: Int, right: String)

func build() -> [TopPair] {
    typealias LocalPair = (left: Int, right: String)
    let keys = ["a", "b"]
    let items: [LocalPair] = keys.enumerated().compactMap { (index, key) -> LocalPair? in
        if index == 0 {
            return LocalPair(index + 1, key)
        }
        return LocalPair(index + 10, key + "!")
    }
    return [TopPair(0, "zero")] + items
}

print(build().map { "\($0.left):\($0.right)" }.joined(separator: ","))

struct Tag: Hashable {
    let name: String
}

func testMerge(_ input: [Tag: Int]) -> Int {
    var result: [Tag: Int] = [Tag(name: "base"): 1]
    result.merge(input.lazy.filter { $0.value > 0 }, uniquingKeysWith: { _, rhs in rhs })
    return result.count
}

func testMergePairs(_ input: [Tag: any Sendable]) -> Int {
    var result: [Tag: Any] = [Tag(name: "base"): 1]
    result.merge(input, uniquingKeysWith: { _, rhs in rhs })
    return result.count
}

print(testMerge([Tag(name: "a"): 2, Tag(name: "b"): 0]))
print(testMergePairs([Tag(name: "c"): "ok"]))

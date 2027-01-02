func takeArray(_ a: [UInt8]) -> Int { a.count }
func test(_ lhs: [UInt8], _ i: Int, _ j: Int) -> Int {
    let head = lhs[i ..< j].filter { $0 > 1 }
    return takeArray(head)
}
print(test([0, 2, 1, 3, 4], 1, 5))

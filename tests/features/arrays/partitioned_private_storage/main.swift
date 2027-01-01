@inline(never)
func other(_ index: Int) -> [Int] {
    var result = [Int]()
    result.append([3, 5, 7, 9, 11][index])
    result.append([Token?](repeating: nil, count: 3).count)
    return result
}
print(values(2), other(4))

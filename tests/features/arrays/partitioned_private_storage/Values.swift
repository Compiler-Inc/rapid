final class Token {}
@inline(never)
func values(_ index: Int) -> [Int] {
    var result = [Int]()
    result.append([3, 5, 7, 9, 11][index])
    result.append([Token?](repeating: nil, count: 2).count)
    return result
}

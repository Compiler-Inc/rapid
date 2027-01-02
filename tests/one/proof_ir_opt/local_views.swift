nonisolated(unsafe) var visited: [Int] = []

@inline(never)
func applyViews(_ input: [Int]) -> [Int] {
    let mapped = input.lazy.map { x -> Int in
        visited.append(x)
        return x &* 3
    }
    let filtered = input.lazy.filter { x in
        visited.append(~x)
        return x > 0
    }
    var result = [0]
    result += mapped
    result.append(Array(filtered).count)
    result.append(contentsOf: mapped)
    return result
}

@inline(never)
func choose(_ input: [Int], _ flag: Bool, _ increment: Int) -> [Int] {
    var mapped = input.lazy.map { $0 &- 1 }
    if flag { mapped = input.lazy.map { $0 &+ increment } }
    var values = [Int]()
    values += mapped
    return values
}

let a = [-3, 0, 17]
let empty = applyViews([])
precondition(empty == [0, 0] && visited.isEmpty)
let output = applyViews(a)
precondition(output == [0, -9, 0, 51, 1, -9, 0, 51])
precondition(visited == [-3, 0, 17, 2, -1, -18, -3, 0, 17])
precondition(choose(a, true, 7) == [4, 7, 24])
precondition(choose(a, false, 7) == [-4, -1, 16])
print(output, visited)

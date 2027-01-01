enum Stop: Error {
    case at(Int)
}

@inline(never)
func select(_ source: [Int], _ include: (Int) throws -> Bool) rethrows -> [Int] {
    try source.filter { try include($0) }
}

@inline(never)
func probe(_ source: [Int], _ stop: Int) -> [Int] {
    var seen: [Int] = []
    do {
        let output = try select(source) { value in
            seen.append(value)
            if value == stop { throw Stop.at(value) }
            return value % 3 == 1
        }
        precondition(seen == source)
        return output
    } catch Stop.at(let n) {
        precondition(n == stop)
        precondition(seen.last == stop && seen.count == stop + 1)
        return seen
    } catch {
        fatalError()
    }
}
let input = Array(0..<24)
precondition(probe([], 0).isEmpty)
precondition(probe(input, 0) == [0])
precondition(probe(input, 9) == Array(0...9))
precondition(probe(input, 23) == input)
precondition(probe(input, 24) == [1, 4, 7, 10, 13, 16, 19, 22])
precondition(input == Array(0..<24))

@inline(never)
func everyThird(_ input: [Int]) -> [Int] {
    var counter = 0
    let result = select(input) { _ in
        counter += 1
        return counter % 3 == 0
    }
    precondition(counter == input.count)
    return result
}
precondition(everyThird(input) == [2, 5, 8, 11, 14, 17, 20, 23])

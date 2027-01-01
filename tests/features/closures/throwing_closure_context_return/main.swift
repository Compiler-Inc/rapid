struct Boom: Error {}

func run<T>(_ body: () throws -> T) -> T? {
    return try? body()
}

var counter = 0
let list: [Int?] = [
    run {
        counter += 1
        return counter
    },
    run {
        counter += 1
        throw Boom()
    }
]
print(list.compactMap { $0 })
print(counter)

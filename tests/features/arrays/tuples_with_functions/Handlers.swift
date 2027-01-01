typealias Handler = (String) -> Int

/// A tuple with a function in it is one element of an array, also when it is written without labels.
final class Center {
    private var handlers: [String: [(id: Int, run: Handler)]] = [:]
    private var next = 0

    func on(_ name: String, _ run: @escaping Handler) -> Int {
        next += 1
        handlers[name, default: []].append((next, run))
        return next
    }

    func off(_ name: String, _ id: Int) { handlers[name]?.removeAll { $0.id == id } }

    func fire(_ name: String, _ value: String) -> [Int] { handlers[name, default: []].map { $0.run(value) } }

    func replace(_ name: String, _ run: @escaping Handler) { handlers[name] = [(0, run)] }
}

func steps(_ factor: Int) -> [(String, (Int) -> Int)] {
    var all: [(String, (Int) -> Int)] = []
    all.append(("times", { $0 * factor }))
    all.insert(("plus", { $0 + factor }), at: 0)
    let last: (String, (Int) -> Int) = ("minus", { $0 - factor })
    all.append(last)
    return all
}

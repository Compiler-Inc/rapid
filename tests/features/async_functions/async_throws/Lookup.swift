enum LookupError: Error {
    case missing(name: String, code: Int)
    case closed
}

struct Directory {
    var open: Bool
    let names: [String]

    func position(of name: String) async throws -> Int {
        guard open else { throw LookupError.closed }
        await Task.yield()
        for (index, candidate) in names.enumerated() where candidate == name {
            return index + 10
        }
        throw LookupError.missing(name: name, code: names.count * -3)
    }
}

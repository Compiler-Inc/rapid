func positions(of names: [String], in directory: Directory) async throws -> [Int] {
    var found: [Int] = []
    for name in names {
        found.append(try await directory.position(of: name))
    }
    return found
}

func outcome(of names: [String], in directory: Directory) async -> String {
    do {
        let found = try await positions(of: names, in: directory)
        return "found \(found)"
    } catch LookupError.missing(let name, let code) {
        return "missing \(name) \(code)"
    } catch {
        return "failed \(error)"
    }
}

func firstPosition(of name: String, in directory: Directory) async -> Int? {
    return try? await directory.position(of: name)
}

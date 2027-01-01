func explain(_ text: String) -> String {
    do {
        let value = try number(from: text)
        return "\(value)"
    } catch {
        switch error {
        case .empty: return "empty"
        case .bad(let character, let position): return "bad \(character) at \(position)"
        }
    }
}

func failure(_ major: String, _ minor: String) -> DigitError? {
    do {
        _ = try Version(major, minor)
        return nil
    } catch {
        return error
    }
}

func erased(_ text: String) throws -> Int {
    return try number(from: text) + 1
}

func sum(_ a: String, _ b: String) throws(DigitError) -> Int {
    let left = try number(from: a)
    let right = try number(from: b)
    return left + right
}

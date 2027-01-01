@dynamicMemberLookup
struct Settings {
    var values: [String: Int] = [:]
    subscript(dynamicMember name: String) -> Int? {
        get { values[name] }
        set { values[name] = newValue }
    }
}

@dynamicMemberLookup
struct Commands {
    subscript(dynamicMember name: String) -> (Int) -> String { { "\(name) \($0)" } }
}

@dynamicMemberLookup
enum Keys {
    static let own = "own"
    static subscript(dynamicMember name: StaticString) -> String { "key \(name)" }
}

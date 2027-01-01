@dynamicMemberLookup
struct Record {
    private var fields: [String: Int] = [:]
    var name: String

    init(name: String) {
        self.name = name
    }

    subscript(dynamicMember key: String) -> Int {
        get { fields[key] ?? -1 }
        set { fields[key] = newValue }
    }

    subscript(dynamicMember key: String) -> String {
        return "<\(key)>"
    }

    var size: Int { fields.count }
}

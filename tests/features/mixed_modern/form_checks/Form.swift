struct Form {
    var name: String
    var age: Int
    var agreed: Bool
    var email: String?
}

struct Check {
    let label: String
    let passes: (Form) -> Bool
}

func longer(_ path: KeyPath<Form, String>, than count: Int, _ label: String) -> Check {
    return Check(label: label) { $0[keyPath: path].count > count }
}

func present<Value>(_ path: KeyPath<Form, Value?>, _ label: String) -> Check {
    return Check(label: label) { $0[keyPath: path] != nil }
}

func holds(_ path: KeyPath<Form, Bool>, _ label: String) -> Check {
    return Check(label: label, passes: { $0[keyPath: path] })
}

protocol Tagged: class {}
class Root {}
extension Root: Tagged {}

class Access: Root {
    var label = "default"
}

extension Access {
    convenience init(label: String) {
        self.init()
        self.label = label
    }
}

struct Entry<T> {
    let value: T
    let access: Access

    init(_ value: T, access: Access = Access()) {
        self.value = value
        self.access = access
    }
}

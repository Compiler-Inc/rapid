public let catalog = Catalog()
let defaults = Defaults()
let absent = Maybe()

public struct Catalog: Sendable {
    fileprivate init() {}
}

extension Catalog {
    var items: [Entry] { [Entry(code: 1), Entry(code: 1), Entry(code: 3)] }
}

struct Defaults {
    let values = [Entry(code: 2), Entry(code: 3)]
}

struct Entry {
    let code: Int
}

struct Maybe {
    init?() { return nil }
}

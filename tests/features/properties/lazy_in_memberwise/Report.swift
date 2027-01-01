struct Report {
    let title: String
    lazy var summary = "about " + title
    var pages = 3
    private lazy var secret = 7

    mutating func reveal() -> Int { secret }
}

struct Series<Item> {
    let first: Item
    lazy var all: [Item] = [first, first]
    fileprivate(set) lazy var count: () -> Int = { 2 }
}

struct Hidden {
    fileprivate lazy var code = 41
    private var step: Int

    static func made() -> [Hidden] { [Hidden(step: 1), Hidden(code: 5, step: 2)] }
    mutating func next() -> Int {
        code += step
        return code
    }
}

struct Plain { lazy var word: String? = "w" }

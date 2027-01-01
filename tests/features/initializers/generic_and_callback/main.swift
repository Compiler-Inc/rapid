class Group {
    var count: Int
    required init() { count = 1 }
    required init<S>(_ values: S) where S: Sequence, S.Element == Int {
        count = Array(values).count
    }
    init(_ configure: @escaping (Group) -> Void) {
        count = 2
        configure(self)
    }
}

final class Named<Tag>: Group {
    var tag: Tag?
    override init(_ configure: @escaping (Named<Tag>) -> Void) {
        super.init()
        configure(self)
    }
    required init() { super.init() }
    required init<S>(_ values: S) where S: Sequence, S.Element == Int {
        super.init(values)
    }
}

let group = Named<String> { $0.tag = "sample" }
print(group.count, group.tag!, Named<String>([1, 2, 3]).count)

protocol Inspectable {}

extension Inspectable {
    var emptyMirror: Mirror {
        return Mirror(self, children: [:])
    }
}

struct SampleItem: Inspectable {
    let value: Int
}

func runMirrorEmptyChildren() -> String {
    let item = SampleItem(value: 42)
    let mirror = item.emptyMirror
    let count = mirror.children.count
    let same = mirror.subjectType == SampleItem.self
    return "\(count) \(same)"
}

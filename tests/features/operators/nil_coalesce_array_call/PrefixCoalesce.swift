struct Entry {
    let tag: Int
    let keep: Bool
}

struct EntryList: Collection {
    let entries: [Entry]
    var startIndex: Int { entries.startIndex }
    var endIndex: Int { entries.endIndex }
    func index(after i: Int) -> Int { entries.index(after: i) }
    subscript(_ i: Int) -> Entry { entries[i] }

    init(entries: some Sequence<Entry>) {
        self.entries = Array(entries)
    }
}

struct Holder {
    let leading: EntryList
}

func leadingKept(_ holder: Holder?) -> EntryList {
    let prefix = holder?.leading.prefix(while: { $0.keep }) ?? []
    return EntryList(entries: prefix)
}

func runNilCoalesceArrayCall() -> String {
    let a = Holder(leading: EntryList(entries: [Entry(tag: 1, keep: true), Entry(tag: 2, keep: true), Entry(tag: 3, keep: false)]))
    let b = Holder(leading: EntryList(entries: [Entry(tag: 4, keep: false)]))
    let r1 = leadingKept(a).map { String($0.tag) }.joined(separator: ",")
    let r2 = leadingKept(b).count
    let r3 = leadingKept(nil).count
    return "\(r1) \(r2) \(r3)"
}

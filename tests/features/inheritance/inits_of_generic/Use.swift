func books() {
    let pages = Pages(items: [10, 20], label: "pages")
    print(pages.total, pages.label, pages.read)
    print(Pages(only: 7, label: "seven")?.total ?? -1, Pages(only: nil, label: "none")?.total ?? -2)
    let empty = Pages(label: "empty")
    print(type(of: empty), empty.items.count)
    let marked = Marked(mark: "abc")
    print(marked.total, marked.read, marked.label)
    print(Marked(last: 9)?.total ?? -1, Marked(last: nil)?.total ?? -1)
    let pairs = Pairs(items: [("a", 1), ("b", 2)], label: "pairs")
    print(pairs.keys, type(of: pairs))
}

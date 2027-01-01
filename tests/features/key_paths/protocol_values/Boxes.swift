/// A key path that starts at a protocol type asks what is in the box.
func readBoxes() {
    let all: [any Named] = [Tag(), Node(), Tag(id: 3, name: "last")]
    print(all.map(\.id), all.map(\.name), all.map(\.badge), all.map(\.name.count))
    let id: KeyPath<any Named, Int> = \.id
    print(all[1][keyPath: id], type(of: id))

    var one: any Named = Tag()
    one[keyPath: \.name] = "new"
    let name = \(any Named).name
    one[keyPath: name] += "er"
    print(one.name, name == \(any Named).name)

    let counters: [any Counting] = [Counter()]
    counters[0][keyPath: \.count] = 8
    print(counters.map(\.count))
}

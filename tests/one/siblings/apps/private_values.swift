struct Picker {
    var big: Bool
    var theme: Theme { big ? .big : .small }
    var named: Theme { big ? Theme.middle : shared }
    var key: Key { big ? Marks.first : Key(a: 1, b: "b") }
    var words: [Int: String] { big ? Marks.all : [:] }
}
func run() {
    for p in [Picker(big: true), Picker(big: false)] {
        print(p.theme.size, p.named.size, p.key.a, p.words.count, p.big ? Marks.both.1 : Marks.used)
    }
    Marks.used += 1
    let sizes = [true, false].map { $0 ? shared : .big }.map(\.size)
    print(sizes, Marks.used, paint(sizes.isEmpty ? .plain : .middle))
}

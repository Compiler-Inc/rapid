func read<H: Checked>(_ x: H) -> H.Item {
    x.fetch()
}
func name<H: Checked>(_ x: H) -> String {
    String(describing: H.Item.self)
}
let box = Box(7)
let text = Text("hello")
let group = Group([2, 4])
print(name(box), read(box))
print(name(text), read(text))
print(name(group), read(group))

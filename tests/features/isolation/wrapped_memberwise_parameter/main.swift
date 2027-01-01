@propertyWrapper struct Wrapper<Value> {
    var wrappedValue: Value
}
@MainActor struct Layout {
    @Wrapper var size = 3
    let render: (Int) -> Int
}
func build() -> Layout {
    Layout(render: { $0 + 1 })
}
let layout = build()
print(type(of: layout) == Layout.self)

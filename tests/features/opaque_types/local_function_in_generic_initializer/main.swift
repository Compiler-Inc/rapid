protocol Mark { var id: Int { get } }
struct Widget: Mark { let id: Int }
struct Wrapper<T: Mark>: Mark {
    let value: T
    var id: Int { value.id * 2 }
}

struct Box {
    let item: any Mark

    init?(_ source: some Sendable) {
        func enclosed(_ value: some Mark) -> some Mark { Wrapper(value: value) }
        guard let mark = source as? any Mark else { return nil }
        item = enclosed(mark)
    }
}

print(Box(Widget(id: 6))?.item.id ?? 0)
print(Box(0) == nil)

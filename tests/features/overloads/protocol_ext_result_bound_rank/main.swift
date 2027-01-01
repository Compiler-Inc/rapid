protocol Tag {}
protocol Store {}

extension Store {
    func pick<T>(_ key: Int) -> T? { nil }
    func pick<T>(_ key: Int) -> T? where T: Tag { nil }
    func pick<T>(_ key: Int) -> T? where T: Sequence, T.Iterator.Element: Tag { nil }
}

struct MyTag: Tag {}
struct Box: Store {}

func checkTag<T, S>(_ store: S, as _: T.Type) -> Bool where T: Tag, S: Store {
    let v: T? = store.pick(1)
    return v == nil
}

func checkSeq<T, S>(_ store: S, as _: T.Type) -> Bool where T: Sequence, T.Iterator.Element: Tag, S: Store {
    let v: T? = store.pick(1)
    return v == nil
}

let box = Box()
print(checkTag(box, as: MyTag.self))
print(checkSeq(box, as: [MyTag].self))

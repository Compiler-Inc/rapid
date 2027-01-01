protocol Line {
    subscript(_ index: Int) -> Int { get set }
}

struct Row: Line {
    var value: Int
    subscript(_ index: Int) -> Int {
        get { value + index }
        set { value = newValue - index }
    }
}

struct Slot<T> {
    var item: T
    var view: T {
        get {
            print("read")
            return item
        }
        _modify {
            print("write")
            yield &item
        }
    }
}

func index() -> Int { 1 }

var slot = Slot<any Line>(item: Row(value: 7))
print(slot.view[index()])
slot.view[index()] += 1
print(slot.item[0])

var optional = Slot<(any Line)?>(item: Row(value: 11))
print(optional.view?[index()] ?? 0)
optional.item = nil
print(optional.view?[index()] ?? 0)

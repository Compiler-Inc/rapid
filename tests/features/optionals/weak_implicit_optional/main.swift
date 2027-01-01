class Record {
    let id: Int
    init(_ id: Int) { self.id = id }
}

final class Element<Value>: Record {}

func number(_ record: Record) -> Int { record.id }
func matches(_ object: AnyObject, _ record: Record) -> Bool { object === record }

final class Link<Value> {
    weak var item: Element<Value>!

    func show(_ record: Record) {
        print(number(item), matches(self.item, record))
    }

    func isEmpty() -> Bool {
        let current: Record? = item
        return current == nil
    }
}

let link = Link<Int>()
print(link.isEmpty())
let element = Element<Int>(31)
link.item = element
link.show(element)
link.item = nil
print(link.isEmpty())

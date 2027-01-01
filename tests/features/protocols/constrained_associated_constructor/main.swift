protocol Tagged {}

protocol Source: Tagged {
    associatedtype Item
}

protocol Sink {
    associatedtype Item
    func record(_ item: Item) -> Int
    func inspect(_ item: Item?) -> Int
}

protocol Sized {
    init(size: Int)
}

protocol Stream: Source where Item: Sized {}

extension Stream where Self: Sink {
    func send(_ size: Int) -> Int {
        record(Item(size: size))
    }

    func preview(_ size: Int) -> Int {
        let item = Item(size: size)
        return inspect(item)
    }
}

struct Parcel: Sized {
    let size: Int
}

struct Link: Stream, Sink {
    typealias Item = Parcel
    func record(_ item: Parcel) -> Int { item.size + 1 }
    func inspect(_ item: Parcel?) -> Int { item?.size ?? -1 }
}

print(Link().send(8), Link().preview(15))

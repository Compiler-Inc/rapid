struct Pair<Value, Tag> {
    var value: Value
}

struct Marker {}
struct Wrapped<T> {}

extension Pair where Tag == Value {
    func concrete() -> Int { 1 }
    func erased() -> Int { 2 }
    func wrapped() -> Int { 3 }
    func promoted() -> Int { 4 }
}

extension Pair where Tag == Wrapped<Value> {
    func wrapped() -> Int { 5 }
}
extension Pair where Tag == Marker {
    func concrete() -> Int { 6 }
}
extension Pair where Tag == Any {
    func erased() -> Int { 7 }
}
extension Pair where Tag == Value? {
    func promoted() -> Int { 8 }
}

func probe<T>(_ value: T) {
    print(Pair(value: value).concrete(), Pair(value: value).erased())
    print(Pair(value: value).wrapped(), Pair(value: value).promoted())
}
probe(9)

protocol Container {
    associatedtype Item
    associatedtype Status
}

struct Sample<Item, Status>: Container {
    var item: Item
}

extension Container where Item: Container, Status == Item.Status {
    func select() -> Int { 11 }
}
extension Container where Item: Container, Status == Never {
    func select() -> Int { 12 }
}

func nested<T, S>(_ sample: Sample<T, S>) -> Int {
    Sample(item: sample).select()
}
print(nested(Sample<Int, Marker>(item: 5)))
print(Sample<Sample<Int, Marker>, Marker>(item: Sample(item: 5)).select())

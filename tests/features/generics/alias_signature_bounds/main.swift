protocol Counted {
    var count: Int { get }
}
protocol Tagged {
    var tag: String { get }
}

struct Item: Counted, Tagged {
    let count: Int
    let tag: String
}

enum Fault: Error { case missing }
typealias Outcome<T> = Result<T, Fault> where T: Counted
typealias Entry<T: Counted & Tagged> = Result<T, Fault>

func size(_ input: Counted) -> Int { input.count }
func name(_ input: Tagged) -> String { input.tag }

struct Queue {
    func submit<T>(_ item: T, completion: @escaping (Outcome<T>) -> Void) -> Int {
        completion(.success(item))
        return size(item)
    }
}

func save<T>(_ item: T) -> Entry<T> {
    print(name(item), size(item))
    return .success(item)
}

let item = Item(count: 7, tag: "seven")
let n = Queue().submit(item) { result in
    if case .success(let value) = result { print(value.tag) }
}
print(n)
if case .success(let value) = save(item) { print(value.count) }

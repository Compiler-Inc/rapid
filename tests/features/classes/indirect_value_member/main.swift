final class Counter {
    var count = 17
}

struct Entry<Extra> {
    let extra: Extra
    let counter: Counter
    let first = 1
    let second = 2
    let third = 3

    func read() -> Int { counter.count }
    func increment() { counter.count += 1 }
}

struct Record {
    let entry: Entry<Int>
    weak var observer: Counter?
    func read() -> Int { entry.counter.count }
}

let counter = Counter()
let entry = Entry(extra: 0, counter: counter)
let record = Record(entry: entry, observer: counter)
print(entry.read(), record.read())
entry.increment()
print(counter.count, entry.read(), record.read())

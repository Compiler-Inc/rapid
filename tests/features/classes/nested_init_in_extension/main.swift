class Counter {
    private init() {}
    func read() -> Int { 0 }
}

extension Counter {
    final class Stored: Counter {
        var value: Int
        init(_ value: Int) {
            self.value = value
            super.init()
        }
        override func read() -> Int { value }
    }
}

func writer<T: AnyObject>(_ target: T, _ path: ReferenceWritableKeyPath<T, Int>) -> (Int) -> Void {
    { [weak target] in target?[keyPath: path] = $0 }
}

let stored = Counter.Stored(3)
let counter: Counter = stored
let update = writer(stored, \.value)
print(counter.read())
update(8)
print(counter.read())

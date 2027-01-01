import Foundation

class Counter: NSObject {
    @objc dynamic private var count = 0
    @objc dynamic private func change(_ delta: Int) { count += delta }

    func next() -> Int {
        change(1)
        return count
    }
}

final class Stepper: Counter {}

let counter = Stepper()
counter.setValue(5, forKey: "count")
print(counter.next(), counter.next())

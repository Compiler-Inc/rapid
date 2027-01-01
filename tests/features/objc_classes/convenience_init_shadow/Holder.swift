import Foundation

class Holder {
    let value: Base
    init(a: Base) { self.value = a }
    convenience init(flag: Bool) {
        self.init(a: flag ? Base() : Sub())
    }
}

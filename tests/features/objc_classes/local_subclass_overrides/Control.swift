import Foundation

@objcMembers
class ControlBase: NSObject {
    var count: Int = 0
    override init() {
        super.init()
    }
    required init?(code: Int) {
        self.count = code
        super.init()
    }
    func adjust(by delta: Int) -> Int {
        count += delta
        return count
    }
    func hit(at value: Int) -> Bool {
        return value >= 0 && value <= count
    }
    func report() -> Int {
        count
    }
}

extension ControlBase {
    class func make(bonus: Int, onPing: @escaping () -> Void) -> ControlBase {
        class LocalControl: ControlBase {
            var onPing: () -> Void = {}
            var bonus: Int = 0
            override init() {
                super.init()
            }
            required init?(code: Int) {
                super.init(code: code)
            }
            override func adjust(by delta: Int) -> Int {
                return super.adjust(by: delta + bonus)
            }
            override func hit(at value: Int) -> Bool {
                return super.hit(at: value - bonus)
            }
            override var description: String {
                return "local:\(bonus)"
            }
            @objc func ping() {
                onPing()
            }
        }
        let item = LocalControl()
        item.bonus = bonus
        item.onPing = onPing
        return item
    }
}

func runLocalSubclass() {
    var pings = 0
    let c = ControlBase.make(bonus: 3) { pings += 1 }
    print(c.adjust(by: 4), c.report(), c.hit(at: 10), c.hit(at: 11), c.description)
    let sel = NSSelectorFromString("ping")
    print(c.responds(to: sel))
    if c.responds(to: sel) {
        _ = c.perform(sel)
    }
    print(pings)
}

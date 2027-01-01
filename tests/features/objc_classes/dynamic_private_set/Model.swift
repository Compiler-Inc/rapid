import Foundation

class Model: NSObject {
    @objc dynamic private(set) var ready = false
    private var _label: String?
    @objc private(set) dynamic var label: String? {
        get { _label }
        set { _label = newValue }
    }
    private var _plain: String?
    @objc private(set) var plain: String? {
        get { _plain }
        set { _plain = newValue }
    }
    func update() {
        ready = true
        label = "ok"
        plain = "p"
    }
}

final class FinalModel: NSObject {
    @objc dynamic private(set) var ready = false
    func update() { ready = true }
}

open class OpenModel: NSObject {
    @objc dynamic private(set) var ready = false
    @objc dynamic final private(set) var locked = false
    func update() { ready = true; locked = true }
}

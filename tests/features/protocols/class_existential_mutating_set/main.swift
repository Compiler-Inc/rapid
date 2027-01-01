class Base {
    var flag = false
}

protocol Toggleable {
    var enabled: Bool { get set }
}

extension Base: Toggleable {
    var enabled: Bool {
        get { flag }
        set { flag = newValue }
    }
}

class Holder {
    var view: (Base & Toggleable)!
    func turnOn() {
        view.enabled = true
    }
}

let h = Holder()
h.view = Base()
h.turnOn()
print(h.view.enabled)

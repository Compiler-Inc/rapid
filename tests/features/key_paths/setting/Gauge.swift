struct Needle {
    var angle = 1
    var scaled: Int {
        get { print("get scaled"); return angle * 10 }
        set { print("set scaled"); angle = newValue / 10 }
    }
}

struct Gauge {
    var raw = 0
    var needle = Needle()
    var level: Int {
        get { print("get level"); return raw }
        set { print("set level", newValue); raw = newValue }
    }
    var remote: Int {
        get { print("get remote"); return 0 }
        nonmutating set { print("set remote", newValue) }
    }
    var inner: Needle {
        get { print("get inner"); return needle }
        set { print("set inner"); needle = newValue }
    }
}

final class Panel {
    var gauge = Gauge()
    var spare: Int? = 4
    var pair = (1, 2)
    var watched = 0 {
        willSet { print("will be", newValue) }
        didSet { print("was", oldValue) }
    }
    var total: Int {
        get { print("get total"); return 0 }
        set { print("set total", newValue) }
    }
}

class Base {
    let x: Int
    let y: Int
    required init(x: Int, y: Int) {
        self.x = x
        self.y = y
    }
    convenience init(x: Int) {
        self.init(x: x, y: 0)
    }
}

class Sub: Base {
    required init(x: Int, y: Int) {
        super.init(x: x, y: y + 100)
    }
}

func runInheritedConvenience() -> String {
    let s = Sub(x: 5)
    return "\(s.x) \(s.y)"
}

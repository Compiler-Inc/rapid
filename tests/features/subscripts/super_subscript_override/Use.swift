class Base {
    var vals = [10, 20, 30]
    subscript(i: Int) -> Int {
        get { vals[i] }
        set { vals[i] = newValue }
    }
}

class Sub: Base {
    override subscript(i: Int) -> Int {
        get { super[i] + 1 }
        set { super[i] = newValue * 2 }
    }
}

func runSuperSubscript() -> String {
    let s = Sub()
    let first = s[1]
    s[1] = 7
    return "\(first)\n\(s.vals[1]) \(s[1])"
}

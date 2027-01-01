struct GuardedSlot: ~Copyable {
    var code: UInt32
    var tag: UInt64

    init(code: UInt32, strict: Bool) {
        self.code = code
        if strict {
            precondition(code != 0, "zero")
            precondition(self.code != 0xFFFFFFFF, "dead")
            self.tag = UInt64(self.code) + 1
        } else {
            self.tag = 0
        }
    }
}

func checkSlots() -> String {
    let a = GuardedSlot(code: 5, strict: true)
    let b = GuardedSlot(code: 5, strict: false)
    return "\(a.tag) \(b.tag)"
}

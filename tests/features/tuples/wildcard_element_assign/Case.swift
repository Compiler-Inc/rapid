struct Maker {
    var count = 0

    mutating func nextPair() -> (first: Int?, second: Bool) {
        count += 1
        if count == 1 { return (nil, true) }
        return (count * 3, false)
    }

    func nested() -> (outer: String, rest: (left: Int, right: Double)) {
        return ("ok", (42, 3.5))
    }
}

func run() {
    var maker = Maker()
    var slot: Int? = 99
    var flag = false
    
    (slot, _) = maker.nextPair()
    print(slot.map { String($0) } ?? "nil", flag)
    
    (slot, _) = maker.nextPair()
    print(slot.map { String($0) } ?? "nil", flag)
    
    (_, flag) = maker.nextPair()
    print(slot.map { String($0) } ?? "nil", flag)
    
    var label = ""
    var inner = 0.0
    (label, (_, inner)) = maker.nested()
    print(label, inner)
    
    (slot, _) = (nil, "ignored")
    print(slot.map { String($0) } ?? "nil")
    
    (slot, _) = (7, "ignored")
    print(slot.map { String($0) } ?? "nil")

}

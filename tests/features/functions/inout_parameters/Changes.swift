struct Box {
    var tag: Int8
    var width: Double
    var label: String
    var counts: [Int]
    var area: Double {
        get { width * width }
        set { width = newValue / 10 }
    }

    mutating func grow() {
        bump(&counts[0], by: 5)
        widen(&width)
    }
}

func bump(_ value: inout Int, by amount: Int) {
    value += amount
}

func widen(_ value: inout Double) {
    value = value * 2 + 0.5
}

func exchange(_ left: inout String, _ right: inout String) {
    let kept = left
    left = right
    right = kept + "'"
}

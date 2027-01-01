final class Slider: Widget {
    var position: Double

    required init(id: Int) {
        position = 0.75
        super.init(id: id * 10)
        caption = "slider"
    }

    init(position: Double) {
        self.position = position
        super.init(id: -8)
    }

    override func describe() -> String { "\(super.describe()) \(position)" }
}

final class Knob: Widget {
    var turns: Int8 = 11

    override func describe() -> String { "knob \(id) \(turns)" }
}

func build(_ types: [Widget.Type], startingAt first: Int) -> [Widget] {
    var result: [Widget] = []
    for type in types {
        result.append(type.init(id: first + result.count))
    }
    return result
}

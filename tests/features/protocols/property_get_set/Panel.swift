func raise(_ control: inout any Adjustable, by amount: Int) {
    control.level += amount
}

func status(of control: any Adjustable) -> String {
    return "\(control.label): \(control.level)"
}

func reset(_ controls: [any Adjustable], to level: Int) -> [any Adjustable] {
    var result = controls
    for index in result.indices {
        result[index].level = level + index
    }
    return result
}

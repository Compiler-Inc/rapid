func areaText(of shape: any Measurable) -> String {
    return "area \(shape.area())"
}

func isLarger(_ first: any Measurable, than second: any Measurable) -> Bool {
    return first.area() > second.area()
}

func standardPlot() -> any Measurable {
    return Rectangle(tag: -3, width: 12, height: 9)
}

func openField(plots: [Int]) -> any Measurable {
    return Field(name: "north meadow beyond the river", fenced: false, plots: plots, offset: 2.75)
}

func store(_ palette: Palette) {
    palette["sky"] = 135
    palette["a very dark shade of green"] = 22
    palette["sky"] += 1000
}

func shadeValue(_ name: String) -> Int {
    return Shade[name]?.rawValue ?? -50
}

func read(_ palette: Palette, _ names: [String]) -> [Int32] {
    var result: [Int32] = []
    for name in names {
        result.append(palette[name])
        result.append(palette[name, default: 77])
    }
    return result
}

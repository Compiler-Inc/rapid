protocol Pattern {
    func cell(_ index: Int) -> String
}

private struct Stripes: Pattern {
    let width: Int
    let mark: String

    func cell(_ index: Int) -> String {
        return (index / width) % 2 == 0 ? mark : "."
    }
}

private struct Offset<Base: Pattern>: Pattern {
    let tilt: Int8
    let base: Base

    func cell(_ index: Int) -> String {
        return base.cell(index + Int(tilt))
    }
}

func stripes(width: Int) -> some Pattern {
    return Stripes(width: width, mark: "#")
}

func shifted(_ tilt: Int8, _ mark: String) -> some Pattern {
    return Offset(tilt: tilt, base: Stripes(width: 3, mark: mark))
}

struct Palette {
    let mark: String

    var main: some Pattern {
        return Stripes(width: 1, mark: mark)
    }
}

func evenNumbers(upTo limit: Int) -> some Collection<Int> {
    return (0...limit).filter { $0 % 2 == 0 }
}

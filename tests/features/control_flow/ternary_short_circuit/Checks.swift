func bothSides(_ probe: Probe) -> Bool {
    return probe.no("a") && probe.yes("b")
}

func eitherSide(_ probe: Probe) -> Bool {
    return probe.yes("c") || probe.yes("d")
}

func mixed(_ probe: Probe) -> Bool {
    return (probe.yes("e") && probe.no("f")) || !(probe.no("g") || probe.no("h"))
}

func choose(_ probe: Probe, _ flag: Bool) -> Int {
    return flag ? probe.number(11) : probe.number(-22)
}

func size(_ n: Int) -> String {
    return n < 10 ? "small" : n < 100 ? "medium" : "large"
}

func firstPresent(_ probe: Probe) -> Int {
    return probe.missing("x") ?? probe.missing("y") ?? probe.number(33)
}

func inBounds(_ values: [Int], _ index: Int) -> Bool {
    return index >= 0 && index < values.count && values[index] != 0
}

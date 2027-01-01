func meters() async -> [String] {
    [await Meter(twice: 2).text(), await Meter(text: "four").text(), await Meter(positive: 4)?.text() ?? "nil"]
}

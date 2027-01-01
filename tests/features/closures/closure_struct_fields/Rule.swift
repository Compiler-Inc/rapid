struct Rule {
    let name: String
    var weight: Int8
    var test: (Int, String) -> Bool
    var score: Double
    var onMatch: (() -> String)?
}

struct Formatter {
    var open = "<"
    var body: (Double) -> String = { "\($0)" }
    var close = ">"

    func callAll(_ values: [Double]) -> String {
        var text = open
        for value in values {
            text += body(value) + close
        }
        return text
    }
}

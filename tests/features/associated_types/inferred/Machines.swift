protocol Machine {
    associatedtype Input
    associatedtype Output
    func run(_ input: Input) -> Output
}

struct Doubler: Machine {
    func run(_ input: Int) -> Double {
        return Double(input) * 2.5
    }
}

struct Slip {
    var code: Int8
    var text: String
    var paid: Bool
}

struct Printer: Machine {
    var header: String

    func run(_ input: Slip) -> String {
        return "\(header): \(input.text) #\(input.code) \(input.paid)"
    }
}

struct Stamper: Machine {
    var code: Int8

    func run(_ input: String) -> Slip {
        return Slip(code: code, text: input, paid: code > 0)
    }
}

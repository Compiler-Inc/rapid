/// Two overloads: the closure is looked at more than once before one is chosen.
struct Made {
    var text: String
    init(body: () -> Int) { text = "number \(body())" }
    init(body: () -> String) { text = "text \(body())" }
}

func numbers() -> [Int] { [4, 5] }

@propertyWrapper struct Doubled {
    var wrappedValue: Int
    init(wrappedValue: Int) { self.wrappedValue = wrappedValue * 2 }
    var projectedValue: String { "<\(wrappedValue)>" }
}

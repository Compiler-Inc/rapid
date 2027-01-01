struct Order: Equatable {
    var item: String
    var quantity: Int
}

struct SplitWords: Stage {
    func process(_ input: String) -> Result<[String], StageError> {
        let words = input.split(separator: " ").map { String($0) }
        return words.isEmpty ? .failure(.empty) : .success(words)
    }
}

struct ParseOrder: Stage {
    let limit: Int

    func process(_ input: [String]) -> Result<Order, StageError> {
        guard input.count == 2, let quantity = Int(input[1]) else {
            return .failure(.rejected("cannot read \(input[0])", code: input.count))
        }
        if quantity > limit {
            return .failure(.rejected("too many", code: quantity))
        }
        return .success(Order(item: input[0], quantity: quantity))
    }
}

func pricing(limit: Int, unit: Double) -> some Stage<String, Double> {
    return SplitWords().then(ParseOrder(limit: limit)).map { Double($0.quantity) * unit }
}

func outcome<Value>(_ input: String, through stage: some Stage<String, Value>) -> String {
    switch stage.process(input) {
    case .success(let value):
        return "ok \(value)"
    case .failure(.empty):
        return "empty"
    case .failure(.rejected(let reason, let code)):
        return "\(reason) (\(code))"
    }
}

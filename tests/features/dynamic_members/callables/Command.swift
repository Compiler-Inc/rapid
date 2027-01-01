@dynamicCallable
struct Command {
    let name: String

    func dynamicallyCall(withArguments values: [Int]) -> String {
        return "\(name) \(values.count) \(values.reduce(0, +))"
    }

    func dynamicallyCall(withKeywordArguments pairs: KeyValuePairs<String, Int>) -> String {
        var text = name
        for (key, value) in pairs {
            text += " \(key.isEmpty ? "_" : key)=\(value)"
        }
        return text
    }
}

func runAll(_ command: Command, _ curve: Polynomial) -> [String] {
    var dice = Dice(seed: 40)
    return [
        command(3, -8, 20),
        command(size: 7, 9, depth: -2),
        "\(curve(3)) \(dice()) \(dice()) \(dice())",
    ]
}

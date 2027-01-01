final class Hen: Animal {
    var eggs: Int
    let name: String

    init(name: String, eggs: Int) {
        self.name = name
        self.eggs = eggs
    }

    var legs: Int { return 2 }

    func describe(_ times: Int) -> String {
        return "\(name) laid \(eggs * times)"
    }
}

func rollCall(_ animals: [any Animal]) -> [String] {
    return animals.map { $0.describe(2) }
}

func legCount(_ animals: [any Animal]) -> Int {
    return animals.reduce(0) { $0 + $1.legs }
}

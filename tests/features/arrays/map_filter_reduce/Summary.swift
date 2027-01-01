func numbers(in texts: [String]) -> [Int] {
    return texts.compactMap { Int($0) }
}

func letters(_ words: [String]) -> [String] {
    return words.flatMap { word in word.map { String($0) } }
}

func cheapNames(_ products: [Product]) -> String {
    return available(products, under: 500)
        .map { $0.name + ":" + String($0.stock) }
        .reduce("") { $0.isEmpty ? $1 : $0 + "," + $1 }
}

func running(_ values: [Int]) -> [Int] {
    return values.reduce(into: []) { sums, value in
        sums.append((sums.last ?? 0) + value)
    }
}

func check(_ products: [Product]) -> (Bool, Bool, String?) {
    return (
        products.allSatisfy { $0.cents > 0 },
        products.contains { $0.stock == 0 },
        products.first { $0.cents > 1000 }?.name
    )
}

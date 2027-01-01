struct Basket {
    var tag: Int8
    private var weights: [Double] = []

    init(tag: Int8) {
        self.tag = tag
    }

    var total: Double {
        get async {
            var sum = 0.0
            for weight in weights {
                await Task.yield()
                sum += weight
            }
            return sum
        }
    }

    var heaviest: Double {
        get async throws {
            guard let top = weights.max() else { throw BasketError.empty(tag) }
            return top
        }
    }

    mutating func add(_ weight: Double) async -> Int {
        weights.append(weight)
        await Task.yield()
        return weights.count
    }

    static func filled(tag: Int8, with weights: [Double]) async -> Basket {
        var basket = Basket(tag: tag)
        for weight in weights {
            _ = await basket.add(weight)
        }
        return basket
    }
}

enum BasketError: Error {
    case empty(Int8)
}

struct Plank {
    var length: Double
    var wood: String
    var knots: Int8
}

enum PlankError: Error {
    case tooShort(Double)
}

func trim(_ plank: inout Plank, by amount: Double) -> String {
    return update(&plank) { item in
        item.length -= amount
        item.knots += 1
        return "\(item.wood) now \(item.length)"
    }
}

func lengths(of planks: [Plank], minimum: Double) throws -> [Double] {
    return try converted(planks) { plank in
        if plank.length < minimum {
            throw PlankError.tooShort(plank.length)
        }
        return plank.length * 2
    }
}

func labelMaker(prefix: String) -> (Plank) -> String {
    return chained({ (plank: Plank) in Int(plank.length) + Int(plank.knots) }, { prefix + "\($0)" })
}

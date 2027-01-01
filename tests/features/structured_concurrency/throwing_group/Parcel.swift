enum ParcelError: Error {
    case tooHeavy(id: Int, by: Double)
    case unreadable(String)
}

struct Parcel {
    let id: Int
    var text: String
    var limit: Double

    func weigh() async throws -> Double {
        await Task.yield()
        guard let weight = Double(text) else { throw ParcelError.unreadable(text) }
        if weight > limit { throw ParcelError.tooHeavy(id: id, by: weight - limit) }
        return weight
    }
}

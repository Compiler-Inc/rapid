func weights(of parcels: [Parcel]) async throws -> [Int: Double] {
    try await withThrowingTaskGroup(of: (Int, Double).self) { group in
        for parcel in parcels {
            group.addTask {
                (parcel.id, try await parcel.weigh())
            }
        }
        var result: [Int: Double] = [:]
        for try await (id, weight) in group {
            result[id] = weight
        }
        return result
    }
}

func report(_ parcels: [Parcel]) async -> String {
    do {
        let table = try await weights(of: parcels)
        var text = ""
        for id in table.keys.sorted() {
            text += "\(id)=\(table[id] ?? 0) "
        }
        return text + "all \(table.count)"
    } catch ParcelError.tooHeavy(let id, let extra) {
        return "parcel \(id) too heavy by \(extra)"
    } catch {
        return "other \(error)"
    }
}

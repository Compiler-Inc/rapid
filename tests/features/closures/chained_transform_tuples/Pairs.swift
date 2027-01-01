struct Holder {
    let entries: [String]
}

func makeRawRows() -> [String] {
    ["z:3", "bad", "a:1", "m:2"]
}

func parseTimeline(_ raw: String) -> [(at: Double, label: String)] {
    return raw.split(separator: ",").compactMap { item in
        let parts = item.split(separator: "@")
        guard parts.count == 2, let time = Double(parts[1]) else {
            return nil
        }
        return (time, String(parts[0]))
    }
    .sorted { $0.at < $1.at }
}

func parseOptionalTimeline(_ raw: String) -> [(at: Double, label: String)]? {
    return raw.split(separator: ",").compactMap { item in
        let parts = item.split(separator: "@")
        guard parts.count == 2, let time = Double(parts[1]) else {
            return nil
        }
        return (time, String(parts[0]))
    }
    .sorted { $0.at < $1.at }
}

func rankedFromCall() -> [(rank: Int, name: String)] {
    return makeRawRows().compactMap { row in
        let parts = row.split(separator: ":")
        guard parts.count == 2, let rank = Int(parts[1]) else {
            return nil
        }
        return (rank, String(parts[0]))
    }
    .sorted { $0.rank < $1.rank }
}

func filteredFromMember(_ holder: Holder) -> [(score: Int, name: String)] {
    return holder.entries.compactMap { row in
        let parts = row.split(separator: ":")
        guard parts.count == 2, let score = Int(parts[1]) else {
            return nil
        }
        return (score, String(parts[0]))
    }
    .filter { $0.score >= 2 }
    .sorted { $0.score < $1.score }
}

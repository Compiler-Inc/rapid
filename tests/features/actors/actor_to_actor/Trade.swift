func trade(_ amounts: [Int], from giver: Purse, to taker: Purse) async -> [String] {
    var notes: [String] = []
    for amount in amounts {
        do {
            let left = try await giver.give(amount, to: taker)
            notes.append("left \(left)")
        } catch PurseError.short(let missing) {
            notes.append("short \(missing)")
        } catch {
            notes.append("unexpected")
        }
    }
    return notes
}

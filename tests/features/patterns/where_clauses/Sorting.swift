func totalCost(_ parcels: [Parcel]) -> Int {
    var sum = 0
    for parcel in parcels where cost(parcel) > 0 {
        sum += cost(parcel)
    }
    return sum
}

func route(_ parcel: Parcel) -> String {
    switch parcel.note {
    case let note? where note.count > 20:
        return "long note"
    case let note? where note.hasPrefix("fragile"):
        return "by hand: " + note
    case "return"?:
        return "back"
    case _? where parcel.express:
        return "express with note"
    case .some:
        return "note"
    case nil where parcel.zone < 0:
        return "unknown zone \(parcel.zone)"
    case nil:
        return "plain"
    }
}

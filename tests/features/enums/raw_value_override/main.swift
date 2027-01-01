func describe<T: RawRepresentable & Hashable>(_ value: T) -> String where T.RawValue == String {
    let roundTrip = T(rawValue: value.rawValue) == value
    return "\(value.rawValue)|\(roundTrip)|\(Set([value, value]).count)"
}

print(describe(DisplayMode.hidden), DisplayMode(rawValue: "brief") == .brief, DisplayMode(rawValue: "bad") == nil)
print(describe(Axis.vertical), Axis(rawValue: "horizontal") == .horizontal, Axis(rawValue: "bad") == nil)
print(describe(Notice.opened), Notice(rawValue: "closed") == .closed, Notice(rawValue: "bad") == nil)
print(SameRawAlias.low.rawValue, SameRawAlias(rawValue: 2) == .high, SameRawAlias(rawValue: 9) == nil)

kinds()
print(family("a"), family("\u{e4}"), family("\u{1F468}\u{200D}\u{1F469}\u{200D}\u{1F466}"), family("\r\n"), family("\n"))
print(Mark.allCases.map(\.rawValue), Mark(rawValue: "\u{e9}") == .accent)

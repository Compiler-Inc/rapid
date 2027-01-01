func conformance() -> String { if #available(macOS 12.0, *) { return style(Date.FormatStyle.self) }; return "old" }
func generic() -> String { if #available(macOS 12.0, *) { return style(IntegerFormatStyle<Int>.self) }; return "old" }
func inside() -> String { if #available(macOS 12.0, *) { return name([Date.FormatStyle].self) }; return "old" }
func condition() -> Bool { if #available(macOS 12.0, *) { return eq([Date.FormatStyle?](), []) }; return false }
func call(_ d: Date) -> Bool { if #available(macOS 12.0, *) { return d.formatted().isEmpty }; return false }
func function(_ d: Date) -> Bool { if #available(macOS 13.0, *) { return d.formatted(.iso8601).isEmpty }; return false }
func globalValue() -> Bool { if #available(macOS 13.0, *) { return URL.homeDirectory.isFileURL }; return false }
func older(_ d: Date) -> Bool { eq(d, d) }
func newCase() -> String { if #available(macOS 15.0, *) { return part(.dayOfYear) }; return "old" }
func isNewCase(_ d: Date) -> Bool { if #available(macOS 15.0, *) { return partOf(d) == .dayOfYear }; return false }

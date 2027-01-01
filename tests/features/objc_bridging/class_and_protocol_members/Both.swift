import AppKit
@MainActor func both(_ d: NSTextView & NSTextFieldDelegate) -> String { "\(d.windowLevel())" }
@MainActor func both2(_ d: NSTextView & NSTextFieldDelegate) -> CGFloat { d.documentVisibleRect.width }
@MainActor func many(_ all: [NSTextView]) -> [Int] { all.map(\.documentVisibleRect.width).map { Int($0) } }
@MainActor func gen<T: NSTextView & NSTextFieldDelegate>(_ d: T) -> CGFloat { d.documentVisibleRect.width + CGFloat(d.windowLevel()) }
@MainActor func ask(_ d: any NSTextInputClient & NSTextFieldDelegate, _ n: Notification) -> String { d.controlTextDidChange?(n); return "\(d.windowLevel?() as Any) \(d.documentVisibleRect == nil)" }
@MainActor func ask2(_ d: NSTextView & NSTextFieldDelegate, _ n: Notification) -> Bool { d.controlTextDidChange?(n) == nil }

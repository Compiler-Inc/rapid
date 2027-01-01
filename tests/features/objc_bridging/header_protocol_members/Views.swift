import AppKit

final class Notes: NSTextView {}
@MainActor func level(_ t: NSTextView) -> Int { t.windowLevel() + 1 }
@MainActor func visible(_ t: Notes) -> CGRect { t.documentVisibleRect }
@MainActor func union<T: Notes>(_ t: T) -> CGRect { t.unionRectInVisibleSelectedRange }
@MainActor func asked(_ t: NSTextView) -> () -> Int { t.windowLevel }
@MainActor func maybe(_ t: any NSTextInputClient) -> Int? { t.windowLevel?() }
@MainActor func maybeVisible(_ t: any NSTextInputClient) -> CGRect? { t.documentVisibleRect }
@MainActor func maybeUnion<T: NSTextInputClient>(_ t: T) -> CGRect? { t.unionRectInVisibleSelectedRange }
@MainActor func path() -> KeyPath<NSTextView, CGRect> { \.documentVisibleRect }
extension NSTextView { func twice() -> Int { windowLevel() + self.windowLevel() + (attributedString().length) } }

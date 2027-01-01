import AppKit
final class Ed: NSTextView { func f() -> Int { super.windowLevel() + 1 }; override func selectedRange() -> NSRange { var r = super.selectedRange(); r.length += 2; return r } }
extension Ed { func g() -> Int { super.selectedRange().length + [1].map { $0 + super.windowLevel() }[0] } }
class Mid<T>: NSTextView { var t: T?; override func validAttributesForMarkedText() -> [NSAttributedString.Key] { super.validAttributesForMarkedText() + [.font] }; override func hasMarkedText() -> Bool { !super.hasMarkedText() } }
final class Low: Mid<Int> { override func hasMarkedText() -> Bool { super.hasMarkedText() }; override func setMarkedText(_ s: Any, selectedRange r: NSRange, replacementRange q: NSRange) { super.setMarkedText("<\(s)>", selectedRange: r, replacementRange: q) }; override var documentVisibleRect: NSRect { super.documentVisibleRect.insetBy(dx: 1, dy: 1) } }

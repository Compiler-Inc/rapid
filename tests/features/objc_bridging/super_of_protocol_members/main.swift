import AppKit
let e = Ed(frame: .zero); print(e.f(), e.selectedRange(), e.g())
let l = Low(frame: CGRect(x: 0, y: 0, width: 20, height: 20)); print(l.hasMarkedText(), l.validAttributesForMarkedText().count - NSTextView(frame: .zero).validAttributesForMarkedText().count)
l.setMarkedText("m", selectedRange: NSRange(location: 0, length: 0), replacementRange: NSRange(location: 0, length: 0)); print(l.string, l.hasMarkedText(), l.documentVisibleRect.width)
let d = Deep(frame: CGRect(x: 0, y: 0, width: 40, height: 30)); print(d.windowLevel(), d.documentVisibleRect.width, d.inside(), d.lazyOne()(), d.level())

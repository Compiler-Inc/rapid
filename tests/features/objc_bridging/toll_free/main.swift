import AppKit
import CoreText

let plain: NSString = "plain", grown = NSMutableString(string: "grown"), core = toCore(plain)
print(core, core === plain, toObject(core) === plain, fromBelow(grown) === grown)
let changing = mutableBack(grown)
print(toAbove(changing).length, mutable(changing) === grown, toRoot(core) === plain)
print(CFErrorGetCode(ofOwnClass(Fault(5))))
let face = NSFont.systemFont(ofSize: 13)
print(CTFontGetSize(font(face)), fontBack(font(face)).pointSize, fontBack(CTFontCreateWithName("Menlo" as CFString, 11, nil)).pointSize)
print(wrapped(plain) as Any, mapped(nil) as Any, mapped(core) as Any, twice(core) as Any)
print(number(kCFBooleanTrue), failure(CFErrorCreate(nil, "d" as CFString, 7, nil)).code)
var h = Holder(plain)
print(h.core, h.maybe as Any)
h.change(grown)
print(h.core, h.maybe as Any)
print(pick(true, "a", core), pick(false, "a", core))
print(later(plain)(), list([plain, grown]), listBack([core]), table([core: "v"]), unique([plain]))
print(count(core), same(plain, core), same(grown, core), size(core), cLength(grown), joined(NSAttributedString(string: "abc")))

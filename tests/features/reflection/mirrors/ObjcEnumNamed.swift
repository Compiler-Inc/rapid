import Foundation
@objc enum OE18: Int { case a, b = 5 }
@objc class Hold18: NSObject { @objc var e = OE18.b; var f: OE18? = nil }
func runObjcEnumNamed() { print(OE18.b, OE18.b.rawValue, type(of: OE18.a), Hold18().e); for c in Mirror(reflecting: Hold18()).children { print(c.label!, c.value) }; print([OE18.a, OE18.b]) }

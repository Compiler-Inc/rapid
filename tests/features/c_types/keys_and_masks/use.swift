import CoreGraphics
import Foundation

@MainActor var checks = 0

@MainActor func check(_ what: String, _ ok: Bool) {
    checks += 1
    print(ok ? "ok" : "WRONG", checks, what)
}

@MainActor func useKeys() {
    let all = attributes(3)
    check("dictionary of keys", all.count == 2 && all[.level] as? Int == 3 && all[.note] as? String == "n3")
    check("names", keys(all) == ["level", "note"])
    let text = NSAttributedString(string: "abc", attributes: all)
    let back = text.attributes(at: 1, effectiveRange: nil)
    check("there and back", back[.level] as? Int == 3 && back.count == 2)
    check("set", resources().count == 2 && resources().contains(.nameKey) && !resources().contains(.isHiddenKey))
    check("type of a file", isDirectory("/tmp/..") == true && isDirectory("/nothing/here") == nil)
    check("same erased", erased(.level) == erased(NSAttributedString.Key("level")) && erased(.level) != erased(.note))
    check("erased as its text", erased(.level) == AnyHashable("level"))
    check("cast", named(NSAttributedString.Key.note) == "key note" && named("a") == "text a" && named(1) == "other")
    let object: AnyObject = NSAttributedString.Key.note as AnyObject
    check("object", object as? NSString == "note" && object as? NSAttributedString.Key == .note)
    check("hash", NSAttributedString.Key("a").hashValue == NSAttributedString.Key("a").hashValue)
}

@MainActor func useMasks() {
    check("json", parse("3", true) as? Int == 3 && parse("3", false) == nil && parse("[1]", false) as? [Int] == [1])
    check("mask", reading(true).contains(.fragmentsAllowed) && !reading(false).contains(.fragmentsAllowed))
    check("units", units().contains(.year) && !units().contains(.day) && units() == [.month, .year])
    check("line caps", sameCap(.round, .round) && !sameCap(.round, .butt))
    check("counted", capCounts([.round, .butt, .round]) == [1: 2, 0: 1])
    check("generic", isIn(CGLineCap.square, [.butt, .square]) && !isIn(CGLineCap.square, [.butt]))
    let (both, common) = sorted(units(), [.year, .day])
    check("generic mask", both == [.year, .month, .day] && common == .year)
}

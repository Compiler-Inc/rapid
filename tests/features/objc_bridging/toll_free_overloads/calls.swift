import Foundation

func calls(_ n: NSString, _ m: NSMutableString, _ c: CFString, _ d: CFMutableString) {
    print("one", one(n), one(m), one(c), one(d))
    print("any", any(n), any(m), any(c), any(d))
    print("object", object(n), object(m), object(c), object(d))
    print("root", root(n), root(m), root(c), root(d))
    print("maybe", maybe(n), maybe(m), maybe(c), maybe(d))
    print("maybeCore", maybeCore(n), maybeCore(m), maybeCore(c), maybeCore(d))
    print("generic", generic(n), generic(m), generic(c), generic(d))
    print("below", below(n), below(m), below(c), below(d))
    print("crossed", crossed(n), crossed(m), crossed(c), crossed(d))
    print("listed", listed([n]), listed([c]))
    print("two", two(n, n), two(n, c))
    let a: NSString = returned(), b: CFString = returned(), e: CFString? = returned()
    print("returned", a, b, e as Any)
    print("text", text("a"), text(n), text(c))
    print("bounded", bounded(n), bounded(m), bounded(c))
    print("hashed", hashed(n), hashed(m), hashed(c))
    print("many", many(n), many(c))
    print("Face", Face(n).made, Face(m).made, Face(c).made, Face(1).made, Face("a").made)
}

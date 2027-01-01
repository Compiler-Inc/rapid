// Values with sizes and alignments of every kind go through each function twice. Compiled by the stock compiler.
import Foundation

struct Big: Equatable { var a: Int8 = 1, b: Int64 = 2, c: Int8 = 3 }
enum Few: Hashable, Comparable { case a, b, c }

func boxes<T>(_ values: T...) {
    let first = values[0], last = values[values.count - 1]
    let b = Box(first), t = Two("key", first), t2 = Two(Few.b, first), o = OverBox(first), i = Outer<T>.In(first)
    for _ in 0..<2 {
        print(box(b), boxed(b), two(t), key(t), value(t), two(t2), key(t2), value(t2), box(t))
        print(overBox(o), overBoxed(o), inner(i), innerBoxed(i), b.a, b.c, t.d, t2.d, o.g)
        put(b, last); put(t, last)
    }
    var p = Pair(one: 1, a: first, b: last, last: 2), q = Pair(one: 3, a: last, b: "text", last: 4)
    print(pair(p), pairB(p), pair(q), pairB(q))
    change(&p, first); change(&q, "other")
    print(pair(p), pairB(p), pair(q), pairB(q), p, q)
    print(unique(Unique(a: 5, t: first, b: 6)))
}
func mixes<T: Comparable>(_ t: T) {
    let m = Mixed(a: 1, pair: Pair(one: 2, a: t, b: 3, last: 4), url: URL(fileURLWithPath: "/"), b: 5)
    print(mixed(m), mixedPart(m))
}

let p = Plain(), third = Third(), over2 = OverOver(), ol = OverLibrary(), ul = UnderLibrary(), bd = Bound(1), bo = BoundOver("s")
var l = Library(a: 1, url: URL(fileURLWithPath: "/"), b: 2)
let c = Counter(), w = WeakOne(p), r = Ref(p), bi = Box(41)
for _ in 0..<2 {
    print(plain(p), derived(third), double(third), over(over2), overText(over2), overList(over2), library(ol), withLibrary(ul))
    print(bound(bd), boundOver(bo), overBox(bo), overBoxed(bo), weakOne(w), unownedOne(w) === p, weakest(w) === p, ref(r), refs(r) === p, boxOfInt(bi), constrained(bi), library(l))
    change(&l)
    print(l, await c.read(), third.x, third.y, third.z, third.w, third.u, third.v, ul.url, ul.after, ol.q, ol.r)
}
boxes(1, 2); boxes(Int8(1), 2); boxes("a", "b"); boxes(Big(), Big(a: 4)); boxes(Few.a, .c); boxes((1.5, "x"), (2.5, "y"))
boxes([1], [2, 3]); boxes(URL(fileURLWithPath: "/a"), URL(fileURLWithPath: "/b")); boxes((), ()); boxes(Optional("o"), nil)
mixes(1); mixes("m"); mixes(Few.c); mixes(Int8(7)); mixes(2.5)
print(watched(Watched()), releases(Releases("r" + "s"), "x" + "y"), packs(Three<Int, (String, Bool)>(a: 1, b: ("a", true))))

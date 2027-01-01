import Lib

func all() {
    print(plain(1), plain(Int.max - 1))
    nothing()
    print(same(3, 3), same("a", "b"), same([1.5], [1.5]))
    print(pair(7))
    do { print(try throwing(1)); print(try throwing(9)) } catch { print("caught \(error)") }
    print(Box("in a box").with([1, 2]), Box(late: 4.5).t)
    var p = Point.make()
    p.move(1)
    print(p.x, p.twice)
    print(Thing(3).me().n)
}
all()

// Our own functions, from the same object.
@_silgen_name("$s1M5newerSbyF") func newer() -> Bool
@_silgen_name("$s1M5olderSbyF") func older() -> Bool
@_silgen_name("$s1M6alwaysSbyF") func always() -> Bool
@_silgen_name("$s1M5neverSbyF") func never() -> Bool
@_silgen_name("$s1M6futureSbyF") func future() -> Bool
@_silgen_name("$s1M4pastSbyF") func past() -> Bool
@_silgen_name("$s1M4callyS2iF") func call(_ n: Int) -> Int
#if OURS
print(newer(), older(), always(), never(), future(), past(), call(5))
#else
var checks = [false, false, false, false, false, false]
if #available(iOS 27.1.2, *) { checks[0] = true }
if #unavailable(iOS 27.1) { checks[1] = true }
if #available(iOS 26.0, *) { checks[2] = true }
if #unavailable(iOS 18.4) { checks[3] = true }
if #available(iOS 27.3.1, *) { checks[4] = true }
if #unavailable(iOS 99) { checks[5] = true }
print(checks[0], checks[1], checks[2], checks[3], checks[4], checks[5], plain(5))
#endif

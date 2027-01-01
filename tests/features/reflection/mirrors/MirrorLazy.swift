struct L13 { lazy var v: Int = 3; var k = 2 }
final class LC13 { lazy var v = "q"; var k = 2 }
func runMirrorLazy() {
    var l = L13(); for c in Mirror(reflecting: l).children { print(c.label!, c.value) }
    _ = l.v; for c in Mirror(reflecting: l).children { print(c.label!, c.value) }
    let c = LC13(); _ = c.v; for x in Mirror(reflecting: c).children { print(x.label!, x.value) }
}

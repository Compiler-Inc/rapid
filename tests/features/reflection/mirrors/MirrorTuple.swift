func runMirrorTuple() {
    let t = (1, b: "x", c: (2.5, false)); let m = Mirror(reflecting: t)
    print(m.subjectType, m.displayStyle!); for c in m.children { print(c.label!, c.value) }
    print(t); debugPrint(t); print(type(of: t)); dump(t)
}

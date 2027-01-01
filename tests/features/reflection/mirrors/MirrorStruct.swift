struct P14 { let x: Int; var y: String; private var z = 1.5; init(x: Int, y: String) { self.x = x; self.y = y } }
func runMirrorStruct() {
    let m = Mirror(reflecting: P14(x: 1, y: "a"))
    print(m.subjectType, m.displayStyle.map { "\($0)" } ?? "nil", m.children.count)
    for c in m.children { print(c.label ?? "-", c.value) }
    print(P14(x: 2, y: "b")); debugPrint(P14(x: 2, y: "b"))
}

func e02() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let f: () -> Any = { print("in"); return () }; print(f())
}
func e03() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { if c { return v }; return 2 }; print(r)
}
func e04() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = one(two(1.5, 1)); print(r)
}
func e06() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(1, one(1.5)); print(r)
}
func e07() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(1, one(d)); print(r)
}
func e08() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(one(d), 1); print(r)
}
func e09() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(s, 1); print(r)
}
func e10() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(1, s); print(r)
}
func e11() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(E.a, 1); print(r)
}
func e12() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(v, w); print(r)
}
func e13() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two([v], [w]); print(r)
}
func e14() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two([v], w); print(r)
}
func e17() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(b, w); print(type(of: r))
}
func e18() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = pair(1.5, 1, 1); print(r)
}
func e19() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = pair(v, w, 1); print(r)
}
func e20() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = into(1, Box(1.5, 2.5)); print(r)
}
func e21() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = [v, 1].map { x in print("in"); return x + 1 }[0]; print(r)
}
func e22() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = [1, 2].first(where: { $0 == 1 }) as Any; print(r)
}
func e23() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    print("\(mk { print("in"); return v })")
}
func e24() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    print(mk { [v].map { $0 + 1 } })
}
func e25() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    print(mk { [v].map { x in print("in"); return x + 1 } })
}
func e26() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    print(mk { [v].map { x in print("in"); return x + 1 }.count })
}
func e28() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: any P = two(v, 1.5); print(r)
}
func e29() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: any P = two(v, d); print(r)
}
func e30() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: any P & Sendable = two(1.5, 1); print(r)
}
func e31() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any? = two(v, w); print(r as Any)
}
func e32() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any? = arr([1, "a"]); print(r as Any)
}
func e33() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: [Any?] = [two(1, 2), one(v)]; print(r)
}
func e34() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(nil, 1.5); print(r as Any)
}
func e35() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(1.5 as Float, 1); print(r)
}
func e36() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(Float(1), 2.5); print(r)
}
func e37() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { print("in"); return mk { v } }; print(r)
}
func e38() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { mk { v } }; print(r)
}
func e40() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    log("\(two(1.5, 1))"); show(mk { log("a"); return s })
}
func e41() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { log("a"); return nil as Int? }; print(r)
}
func e42() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { log("a"); return c ? 1 : nil }; print(r)
}
func e45() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { for i in 0..<3 { if i == 2 { return i } }; return 7 }; print(r)
}
func e46() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { defer { print("d") }; return v }; print(r)
}
func e47() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { () in log("a"); return v }; print(r)
}
func e48() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { let q = { log("b"); return v }; return q() }; print(r)
}
func e49() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { mk { log("a") } }; print(r)
}
func e50() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any? = mk { log("a") }; print(r as Any)
}
func nested() {
    print("e02"); e02()
    print("e03"); e03()
    print("e04"); e04()
    print("e06"); e06()
    print("e07"); e07()
    print("e08"); e08()
    print("e09"); e09()
    print("e10"); e10()
    print("e11"); e11()
    print("e12"); e12()
    print("e13"); e13()
    print("e14"); e14()
    print("e17"); e17()
    print("e18"); e18()
    print("e19"); e19()
    print("e20"); e20()
    print("e21"); e21()
    print("e22"); e22()
    print("e23"); e23()
    print("e24"); e24()
    print("e25"); e25()
    print("e26"); e26()
    print("e28"); e28()
    print("e29"); e29()
    print("e30"); e30()
    print("e31"); e31()
    print("e32"); e32()
    print("e33"); e33()
    print("e34"); e34()
    print("e35"); e35()
    print("e36"); e36()
    print("e37"); e37()
    print("e38"); e38()
    print("e40"); e40()
    print("e41"); e41()
    print("e42"); e42()
    print("e45"); e45()
    print("e46"); e46()
    print("e47"); e47()
    print("e48"); e48()
    print("e49"); e49()
    print("e50"); e50()
}

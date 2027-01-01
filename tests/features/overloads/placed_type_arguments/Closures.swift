func d01() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: AnyHashable = two(1, 2); print(r)
}
func d02() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: AnyHashable = two(v, 2); print(r)
}
func d03() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: AnyHashable = one(v); print(r)
}
func d04() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: AnyHashable? = two(1, 2); print(r as Any)
}
func d05() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: AnyHashable? = two(1.5, 2); print(r as Any)
}
func d06() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(UInt8(3), 1); print(r)
}
func d07() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two("a", Character("b")); print(r)
}
func d08() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = cmp(d, 1); print(r)
}
func d09() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any? = cmp(1, 2); print(r as Any)
}
func d10() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: any P = pp(1.5, 1); print(r)
}
func d11() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = pp(1.5, 1); print(r)
}
func d12() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = h2(1.5, [1]); print(r)
}
func d13() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two((1, 2), (1.5, 2)); print(r)
}
func d14() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(1, v as Any); print(r)
}
func d15() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two([:], ["a": 1]); print(r)
}
func d16() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two([], [1]); print(r)
}
func d17() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(M(integerLiteral: 3), 1); print(r)
}
func d18() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = one([1.5, 1]); print(r)
}
func d19() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two([1.5, 1], [2.5]); print(r)
}
func d20() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(1.5, two(1, 2)); print(r)
}
func d22() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { two(1.5, 1) }; print(r)
}
func d23() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { c ? 1.5 : v == 2 ? 1 : 3 }; print(r)
}
func d24() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(-1.5, -1); print(r)
}
func d25() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(1.5, 0x10); print(r)
}
func d26() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any? = two(o, 1); print(r as Any)
}
func d27() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any? = two(c ? 1 : 2, 3); print(r as Any)
}
func d28() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any? = two(v, 1.5); print(r as Any)
}
func d29() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any? = mk { v }; print(r as Any)
}
func d31() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mix(1.5) { 1 }; print(r)
}
func d32() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mix(d) { 1 }; print(r)
}
func d33() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mix(1.5) { print("in"); return 1 }; print(r)
}
func d34() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = twoc({ 1.5 }, { 1 }); print(r)
}
func d35() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = twoc({ print("in"); return 1 }, { v }); print(r)
}
func d36() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = twoc({ print("in"); return 1 }, { print("in"); return 1.5 }); print(r)
}
func d37() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: any P = mk { print("in"); return 1 }; print(r)
}
func d40() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { guard c else { return 1 }; return 2 }; print(r)
}
func d41() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { mk { print("in"); return 1 } }; print(r)
}
func d42() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { print("in"); return mk { print("in"); return 1 } }; print(r)
}
func d43() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { x() }; print(r)
}
func d44() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = mk { try! thr { print("in"); return v } }; print(r)
}
func d45() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = omk { print("in"); return v } as Any; print(r)
}
func d46() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = omk { print("in"); return v }; print(r)
}
func d47() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = amk { print("in"); return v }; print(r)
}
func d48() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: [Any] = amk { print("in"); return v }; print(r)
}
func d49() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(1.5, 1) as Any; print(r)
}
func d50() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    var r: Any = 0; r = two(1.5, 1); print(r)
}
func d51() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    var r: [Any] = []; r.append(two(1.5, 1)); print(r)
}
func d52() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    func f() -> Any { two(1.5, 1) }; print(f())
}
func d53() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: [String: Any] = ["a": two(1.5, 1), "b": mk { print("in"); return 1 }]; print(r.count)
}
func d54() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    print(type(of: two(1.5, 1)))
}
func d57() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = Box(1.5, 1); print(r)
}
func d58() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = s.tw(1.5, 1); print(r)
}
func d59() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = [two(1.5, 1)]; print(r)
}
func d60() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = (two(1.5, 1), 2); print(r)
}
func closures() {
    print("d01"); d01()
    print("d02"); d02()
    print("d03"); d03()
    print("d04"); d04()
    print("d05"); d05()
    print("d06"); d06()
    print("d07"); d07()
    print("d08"); d08()
    print("d09"); d09()
    print("d10"); d10()
    print("d11"); d11()
    print("d12"); d12()
    print("d13"); d13()
    print("d14"); d14()
    print("d15"); d15()
    print("d16"); d16()
    print("d17"); d17()
    print("d18"); d18()
    print("d19"); d19()
    print("d20"); d20()
    print("d22"); d22()
    print("d23"); d23()
    print("d24"); d24()
    print("d25"); d25()
    print("d26"); d26()
    print("d27"); d27()
    print("d28"); d28()
    print("d29"); d29()
    print("d31"); d31()
    print("d32"); d32()
    print("d33"); d33()
    print("d34"); d34()
    print("d35"); d35()
    print("d36"); d36()
    print("d37"); d37()
    print("d40"); d40()
    print("d41"); d41()
    print("d42"); d42()
    print("d43"); d43()
    print("d44"); d44()
    print("d45"); d45()
    print("d46"); d46()
    print("d47"); d47()
    print("d48"); d48()
    print("d49"); d49()
    print("d50"); d50()
    print("d51"); d51()
    print("d52"); d52()
    print("d53"); d53()
    print("d54"); d54()
    print("d57"); d57()
    print("d58"); d58()
    print("d59"); d59()
    print("d60"); d60()
}

func g10() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(mk { log("a"); return 1 }, 1.5); print(r)
}
func g11() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(1.5, mk { log("a"); return 1 }); print(r)
}
func g12() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Any = two(mk { log("a"); return 1 }, 2); print(r)
}
func g13() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(mk { log("a"); return 1 }, 2); print(r)
}
func j01() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(Sub(), Other()); print(type(of: r))
}
func j02() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(b, Base()); print(type(of: r))
}
func j03() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(v, o); print(r as Any)
}
func j04() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(1, nil); print(r as Any)
}
func j05() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(v, nil); print(r as Any)
}
func j06() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(v, v as Any); print(r)
}
func j07() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(s, s as any P); print(r)
}
func j08() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = add(v, [v as Any]); print(r)
}
func j09() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = add(1, [1.5]); print(r)
}
func j10() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = add(b, [Base()]); print(r.count)
}
func j11() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two([b], [Base()]); print(type(of: r))
}
func j12() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two([Sub()], [Other()]); print(type(of: r))
}
func j13() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(b, nil); print(type(of: r))
}
func j14() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(b, Base() as Base?); print(type(of: r))
}
func j15() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(Sub.self, Other.self); print(r)
}
func j16() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Base = two(b, Other()); print(type(of: r))
}
func j17() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r: Base? = two(b, Other()); print(type(of: r))
}
func j18() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = cls(Sub(), Other()); print(type(of: r))
}
func j19() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = three(Sub(), Other(), Base()); print(type(of: r))
}
func j21() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two([v], [o]); print(r)
}
func j22() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = twoc({ Sub() }, { Other() }); print(type(of: r))
}
func j23() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = mix(b) { Other() }; print(type(of: r))
}
func j24() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = vari(Sub(), Other()); print(type(of: r))
}
func j25() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(o, v); print(r as Any)
}
func j26() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = two(GSub(), GOther()); print(type(of: r))
}
func j27() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = same(v, o); print(r)
}
func j28() {
    let v = 1, d = 1.5, s = S(), b = Sub(), w = "w", o: Int? = 4, c = v == 1; _ = (v, d, s, b, w, o, c)
    let r = same(Sub(), Other()); print(r)
}
func run() {
    print("g10"); g10()
    print("g11"); g11()
    print("g12"); g12()
    print("g13"); g13()
    print("j01"); j01()
    print("j02"); j02()
    print("j03"); j03()
    print("j04"); j04()
    print("j05"); j05()
    print("j06"); j06()
    print("j07"); j07()
    print("j08"); j08()
    print("j09"); j09()
    print("j10"); j10()
    print("j11"); j11()
    print("j12"); j12()
    print("j13"); j13()
    print("j14"); j14()
    print("j15"); j15()
    print("j16"); j16()
    print("j17"); j17()
    print("j18"); j18()
    print("j19"); j19()
    print("j21"); j21()
    print("j22"); j22()
    print("j23"); j23()
    print("j24"); j24()
    print("j25"); j25()
    print("j26"); j26()
    print("j27"); j27()
    print("j28"); j28()
}

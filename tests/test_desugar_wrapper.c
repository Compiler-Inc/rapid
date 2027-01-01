/* Tests of compiler/desugar_wrapper.c: every program must mean the same with its property wrappers rewritten.
 *
 * The wrappers print what is done with them, so that a wrong initializer, a value computed twice or a setter in the
 * place of an initialization shows. */

#include "desugar_harness.h"

/* ---- Wrappers that several programs use ---- */

#define LOGGED \
    "@propertyWrapper struct W<T> {\n" \
    "  var wrappedValue: T { didSet { print(\"W.didSet\", wrappedValue) } }\n" \
    "  init(wrappedValue: T) { print(\"W.init\", wrappedValue); self.wrappedValue = wrappedValue }\n" \
    "  var projectedValue: W<T> { get { self } set { self = newValue } }\n" \
    "}\n" \
    "func say(_ s: String, _ v: Int) -> Int { print(\"eval\", s); return v }\n"

/* Shows every wrapper that is made, set or destroyed. */
#define TRACED \
    "final class Box { let n: Any; init(_ n: Any) { self.n = n; print(\"  make\", n) }; deinit { print(\"  drop\", n) } }\n" \
    "@propertyWrapper struct V<T> { var t: Box\n" \
    "  init(wrappedValue: T) { print(\" wrap\", wrappedValue); t = Box(wrappedValue) }\n" \
    "  var wrappedValue: T { get { t.n as! T } set { print(\" set\", newValue); t = Box(newValue) } } }\n" \
    "func say(_ n: Int) -> Int { print(\"eval\", n); return n }\n"

#define EMPTY \
    "@propertyWrapper struct E<T> {\n" \
    "  var v: T?\n" \
    "  init() { print(\"E.init()\"); v = nil }\n" \
    "  init(wrappedValue: T) { print(\"E.init(w)\", wrappedValue); v = wrappedValue }\n" \
    "  var wrappedValue: T { get { v! } set { print(\"E.set\", newValue); v = newValue } }\n" \
    "}\n"

#define TAGGED \
    "@propertyWrapper struct Tagged<T> {\n" \
    "  var tag: String\n" \
    "  var wrappedValue: T\n" \
    "  init(wrappedValue: T, _ tag: String) { print(\"Tagged.init\", wrappedValue, tag); self.tag = tag; self.wrappedValue = wrappedValue }\n" \
    "  init(_ tag: String, _ value: T) { print(\"Tagged.init\", tag, value); self.tag = tag; wrappedValue = value }\n" \
    "}\n"

#define FIXED \
    "@propertyWrapper struct Fixed<T> {\n" \
    "  let wrappedValue: T\n" \
    "  init(wrappedValue: T) { print(\"Fixed.init\", wrappedValue); self.wrappedValue = wrappedValue }\n" \
    "}\n"

#define BOXED \
    "@propertyWrapper final class Box<T> {\n" \
    "  var wrappedValue: T\n" \
    "  init(wrappedValue: T) { self.wrappedValue = wrappedValue }\n" \
    "  deinit { print(\"Box gone\", wrappedValue) }\n" \
    "  var projectedValue: String { \"box of \\(wrappedValue)\" }\n" \
    "}\n"

#define LATER \
    "@propertyWrapper struct Later<T> {\n" \
    "  var make: () -> T\n" \
    "  init(wrappedValue: @autoclosure @escaping () -> T) { print(\"Later.init\"); make = wrappedValue }\n" \
    "  var wrappedValue: T { get { print(\"Later.get\"); return make() } set { make = { newValue } } }\n" \
    "}\n"

#define OWNED \
    "@propertyWrapper struct Owned<V> {\n" \
    "  var stored: V\n" \
    "  init(wrappedValue: V) { print(\"Owned.init\"); stored = wrappedValue }\n" \
    "  @available(*, unavailable) var wrappedValue: V { get { fatalError() } set { fatalError() } }\n" \
    "  static subscript<O: AnyObject>(_enclosingInstance o: O, wrapped w: ReferenceWritableKeyPath<O, V>, storage s: ReferenceWritableKeyPath<O, Self>) -> V {\n" \
    "    get { print(\"get from\", type(of: o)); return o[keyPath: s].stored }\n" \
    "    set { print(\"set in\", type(of: o)); o[keyPath: s].stored = newValue }\n" \
    "  }\n" \
    "}\n"

#define KEPT \
    "@propertyWrapper struct Kept<T: Codable>: Codable {\n" \
    "  var wrappedValue: T\n" \
    "  init(wrappedValue: T) { self.wrappedValue = wrappedValue }\n" \
    "  init(from d: Decoder) throws { wrappedValue = try T(from: d) }\n" \
    "  func encode(to e: Encoder) throws { try wrappedValue.encode(to: e) }\n" \
    "}\n"

#define BOTH \
    "@propertyWrapper struct Both<T> {\n" \
    "  var wrappedValue: T\n" \
    "  init(wrappedValue: T) { print(\"Both.init(w)\"); self.wrappedValue = wrappedValue }\n" \
    "  init(projectedValue: Both<T>) { print(\"Both.init(p)\"); self = projectedValue }\n" \
    "  var projectedValue: Both<T> { self }\n" \
    "}\n"

static const DsCase k_cases[] = {
    { .name = "struct with a value", .mode = 56, .opt = true, .has = { "private var _count", "self._count.wrappedValue" }, .hasnt = { "@W" },
      .src =
          LOGGED
          "struct S { @W var count: Int = 1; var name = \"n\" }\n"
          "var s = S(); s.count += 1; s.count = 5; print(s.count, s.$count.wrappedValue)\n"
          "s.$count = W(wrappedValue: 9); print(s.count)\n"
          "let t = S(count: 4, name: \"x\"); print(t.count, t.name)\n"
    },
    { .name = "value without annotation", .mode = 56,
      .src =
          LOGGED
          "struct S { @W var n = 3; @W var d = 2.5; @W var t = \"a\"; @W var b = true; @W var list = [1, 2] }\n"
          "var s = S(); s.list.append(3); print(s.n, s.d, s.t, s.b, s.list, type(of: s.list))\n"
    },
    { .name = "class properties", .has = { "private" },
      .src =
          LOGGED
          "class C { @W var a: Int = 1; @W final var b: String = \"b\"; init(_ x: Int) { a = x; b += \"!\" } }\n"
          "let c = C(4); c.a += 1; let same = c; same.a = 7; print(c.a, c.b, c === same)\n"
    },
    { .name = "actor properties", .mode = 56,
      .src =
          LOGGED
          "actor K { @W var a: Int = 1; init(n: Int) { print(\"made\", n) } ; func bump() -> Int { a += 1; return a } }\n"
          "let k = K(n: 1); print(await k.bump(), await k.a)\n"
    },
    { .name = "static properties", .mode = 5, .opt = true, .has = { "private static var _total" },
      .src =
          LOGGED
          "struct S { @W static var total: Int = 3 }\n"
          "enum N { @W static var size = 4 }\n"
          "class C { @W static var z = 5 }\n"
          "print(\"start\"); S.total += 1; N.size = 8; C.z += 2; print(S.total, N.size, C.z)\n"
    },
    { .name = "arguments without a value", .has = { "Tagged<Int>(\"t\", 4)" },
      .src =
          TAGGED
          "struct S { @Tagged(\"t\", 4) var a: Int; var b = 1 }\n"
          "let s = S(); let t = S(a: Tagged(\"u\", 9), b: 2); print(s.a, t.a, t.b)\n"
    },
    { .name = "arguments with a value", .has = { "Tagged<Int>(wrappedValue: 3, \"t\")" },
      .src =
          TAGGED
          "struct S { @Tagged(\"t\") var a: Int = 3 }\n"
          "let s = S(); let t = S(a: 8); print(s.a, t.a)\n"
    },
    { .name = "arguments that decide the type", .refuse = "type of the wrapped property",
      .src =
          "@propertyWrapper struct Clamped<T: Comparable> {\n"
          "  var v: T; let r: ClosedRange<T>\n"
          "  init(wrappedValue: T, _ r: ClosedRange<T>) { self.r = r; v = min(max(wrappedValue, r.lowerBound), r.upperBound) }\n"
          "  var wrappedValue: T { get { v } set { v = min(max(newValue, r.lowerBound), r.upperBound) } }\n"
          "}\n"
          "struct S { @Clamped(0.5...3) var c = 2 }\n"
          "print(S().c)\n"
    },
    { .name = "an argument of the wrapped type decides too", .refuse = "type of the wrapped property",
      .src =
          "@propertyWrapper struct Floor<T: Comparable> { var v: T; let low: T; init(wrappedValue: T, low: T) { self.low = low; v = max(wrappedValue, low) }; var wrappedValue: T { get { v } set { v = max(newValue, low) } } }\n"
          "let base = 0.5\n"
          "struct S { @Floor(low: base) var c = 2 }\n"
          "print(S().c)\n"
    },
    { .name = "clamped", .mode = 56, .opt = true,
      .src =
          "@propertyWrapper struct Clamped<T: Comparable> {\n"
          "  var v: T; let r: ClosedRange<T>\n"
          "  init(wrappedValue: T, _ r: ClosedRange<T>) { self.r = r; v = min(max(wrappedValue, r.lowerBound), r.upperBound) }\n"
          "  var wrappedValue: T { get { v } set { v = min(max(newValue, r.lowerBound), r.upperBound) } }\n"
          "}\n"
          "struct S { @Clamped(0...10) var a = 12; @Clamped<Double>(0...1) var b = 7; @Clamped(1...5) var c: Int = 0 }\n"
          "var s = S(); print(s.a, s.b, s.c); s.a = -4; s.b -= 0.25; s.c = 3; print(s.a, s.b, s.c)\n"
    },
    { .name = "default init", .has = { "E<Int>()" },
      .src =
          EMPTY
          "struct S { @E var a: Int; @E var b: String }\n"
          "var s = S(); s.a = 1; s.b = \"q\"; print(s.a, s.b)\n"
          "let t = S(a: E(wrappedValue: 3)); print(t.a)\n"
    },
    { .name = "optional without a value",
      .src =
          LOGGED
          "struct S { @W var a: Int?; @W var b: String? = nil; @W var c: [Int]? }\n"
          "var s = S(); print(s.a as Any); s.a = 4; let t = S(a: 1, b: \"x\"); print(s.a as Any, t.a as Any, t.b as Any, t.c as Any)\n"
    },
    { .name = "init in a constrained extension is no default", .refuse = "not known",
      .src =
          "@propertyWrapper struct N<T> { var wrappedValue: T; init(wrappedValue: T) { print(\"N.w\"); self.wrappedValue = wrappedValue } }\n"
          "extension N where T: ExpressibleByNilLiteral { init() { print(\"N.()\"); self.init(wrappedValue: nil) } }\n"
          "struct S { @N var a: Int; var c = 0; init(q: Int) { a = q; a = q + 1 } }\n"
          "print(S(q: 4).a)\n"
    },
    { .name = "autoclosure", .has = { "@autoclosure @escaping () -> Int" },
      .src =
          LATER
          "func say(_ s: String, _ v: Int) -> Int { print(\"eval\", s); return v }\n"
          "struct S { @Later var a: Int; @Later var b: Int = say(\"b\", 5) }\n"
          "let s = S(a: say(\"x\", 1)); print(\"--\"); print(s.a, s.b)\n"
          "var u = S(a: say(\"y\", 1), b: say(\"z\", 2)); print(u.a, u.b, u.b); u.a = 6; print(u.a)\n"
    },
    { .name = "composition", .mode = 56,
      .src =
          "@propertyWrapper struct Outer<T> { var wrappedValue: T; init(wrappedValue: T) { print(\"Outer\", type(of: wrappedValue)); self.wrappedValue = wrappedValue }; var projectedValue: Int { 77 } }\n"
          LOGGED
          TAGGED
          "struct S { @Outer @W var a: Int = 1; @Outer @Tagged(\"in\") var b: String = \"z\"; @Outer @W var c: Int }\n"
          "var s = S(c: 5); s.a += 1; s.b = \"y\"; print(s.a, s.b, s.c, s.$a)\n"
          "struct T { @Outer @W var a: Int; init() { a = 1; a = 2 } }\n"
          "print(T().a)\n"
    },
    { .name = "only the inner wrapper has arguments", .refuse = "inner one", .skip_original = true,
      .src =
          LOGGED
          TAGGED
          "struct S { @W @Tagged(\"x\", 1) var a: Int }\n"
          "print(S().a)\n"
    },
    { .name = "class wrapper", .mode = 56, .has = { "nonmutating set" },
      .src =
          BOXED
          "struct S { @Box var a: Int = 1; func poke() { a += 10 } }\n"
          "do { let s = S(); s.poke(); let t = s; t.a = 40; print(s.a, s.$a) }\n"
          "print(\"done\")\n"
    },
    { .name = "class wrapper and lifetime", .mode = 56, .opt = true,
      .src =
          BOXED
          "struct S { @Box var a: Int; init(n: Int) { a = n; let k = self; a = 9; print(k.a) } }\n"
          "do { let s = S(n: 1); s.a = 3; print(s.a) }\n"
          "class C { @Box var b: String = \"one\"; init() { b = \"two\" }; init(again: Int) { b = \"three\"; print(\"made\") }; deinit { print(\"C gone\") } }\n"
          "do { let c = C(); print(c.b); let d = C(again: 1); print(d.$b) }\n"
          "print(\"end\")\n"
    },
    { .name = "mutating getter and nonmutating setter", .has = { "mutating get", "nonmutating set" },
      .src =
          "@propertyWrapper struct Shared { final class B { var v = 0 }; let b = B(); var wrappedValue: Int { get { b.v } nonmutating set { b.v = newValue } }; var projectedValue: Int { get { b.v } nonmutating set { b.v = newValue } } }\n"
          "@propertyWrapper struct Counts { var n = 0; var wrappedValue: Int { mutating get { n += 1; return n } set { n = newValue } } }\n"
          "struct S { @Shared var a; @Counts var m; func q() { a = 3; $a += 4 }; mutating func r() -> Int { m } }\n"
          "var s = S(); s.q(); print(s.a, s.r(), s.r()); s.m = 10; print(s.m)\n"
    },
    { .name = "wrapper that cannot be set", .mode = 56, .hasnt = { "set {" },
      .src =
          FIXED
          "struct S { @Fixed var a: Int = 3; init() {}; init(q: Int) { _a = Fixed(wrappedValue: q) } }\n"
          "print(S().a, S(q: 5).a)\n"
          "struct M { @Fixed var a: Int; @Fixed var b = 2 }\n"
          "print(M(a: 1).b, M(a: 1, b: 3).b)\n"
    },
    { .name = "private setter of the wrapper",
      .src =
          "@propertyWrapper struct Seen<T> { private(set) var wrappedValue: T; init(wrappedValue: T) { self.wrappedValue = wrappedValue }; mutating func force(_ t: T) { wrappedValue = t } }\n"
          "struct S { @Seen var a: Int = 3; mutating func g() { _a.force(8) } }\n"
          "var s = S(); s.g(); print(s.a)\n"
    },
    { .name = "modify in place", .mode = 56, .opt = true, .has = { "_modify" },
      .src =
          "@propertyWrapper struct Tracked { var s = [Int](); init(wrappedValue: [Int]) { s = wrappedValue }\n"
          "  var wrappedValue: [Int] { get { print(\"get\"); return s } set { print(\"set\"); s = newValue } _modify { print(\"modify+\"); yield &s; print(\"modify-\") } } }\n"
          "struct S { @Tracked var a = []; @Tracked var b: [Int] = [] { didSet { print(\"did\") } } }\n"
          "func add(_ x: inout [Int]) { x.append(100) }\n"
          "var s = S(); s.a.append(1); s.b.append(2); s.a[0] += 1; add(&s.a); add(&s.b); print(s.a, s.b)\n"
          "class C { @Tracked var a = [1]; @Tracked var z: [Int] = [2] }\n"
          "let c = C(); c.a.append(4); swap(&c.a, &c.z); print(c.a)\n"
    },
    { .name = "observers", .mode = 56, .has = { "let __ds" },
      .src =
          LOGGED
          "struct S { @W var a: Int = 1 { willSet { print(\"will\", a, newValue) } didSet { print(\"did\", oldValue, a) } }\n"
          "  @W var b: Int = 2 { didSet(before) { print(\"b was\", before) } }\n"
          "  @W var c: Int = 3 { willSet(next) { print(\"next\", next) } } }\n"
          "var s = S(); s.a = 8; s.a += 1; s.b = 4; s.c = 5; print(s.a, s.b, s.c)\n"
    },
    { .name = "observers with #function", .mode = 56,
      .src =
          LOGGED
          "struct S {\n"
          "  @W var a: Int = 1 {\n"
          "    willSet { print(\"will\", #function, newValue) }\n"
          "    didSet { print(\"did\", #function, oldValue) }\n"
          "  }\n"
          "  @W var b: Int = 1 {\n"
          "    willSet {\n"
          "      let c = { #function }\n"
          "      func inner(_ s: String = #function) { print(\"in\", #function, s) }\n"
          "      print(\"bw\", #function, c()); inner()\n"
          "      if newValue < 0 { return }\n"
          "      var nested: Int = 0 { didSet { print(\"nv\", #function) } }\n"
          "      nested = 1\n"
          "    }\n"
          "    didSet {\n"
          "      if oldValue < 0 { return }\n"
          "      print(\"bd\", #function, { #function }())\n"
          "    }\n"
          "  }\n"
          "}\n"
          "var s = S(); s.a = 2; s.b = 3\n"
    },
    { .name = "nonisolated(unsafe) wrapped property", .mode = 56,
      .src =
          LOGGED
          "@MainActor class C {\n"
          "  @W nonisolated(unsafe) var a: Int = 1\n"
          "  nonisolated func readWrite() -> Int { a = 2; return a }\n"
          "}\n"
          "@MainActor struct S {\n"
          "  @W nonisolated(unsafe) var b: Int = 3\n"
          "  nonisolated func read() -> Int { return b }\n"
          "}\n"
          "@MainActor func go() { let c = C(); print(c.readWrite(), S().read()) }\n"
          "await go()\n"
    },
    { .name = "observers that return and recurse",
      .src =
          LOGGED
          "class C { var changes = 0\n"
          "  @W var a: Int = 0 { didSet { if a == oldValue { return }; changes += 1; if a > 5 { a = 5 }; let f = { return 1 }; _ = f() } }\n"
          "  init(x: Int) { a = x; print(\"made\", changes) } }\n"
          "let c = C(x: 1); c.a = 3; c.a = 3; c.a = 9; print(c.a, c.changes)\n"
    },
    { .name = "observers in an initializer",
      .src =
          LOGGED
          "struct S { @W var a: Int { didSet { print(\"did\", oldValue, a) } }; init(x: Int) { a = x; print(\"mid\"); a = 7 } }\n"
          "var s = S(x: 1); print(\"out\"); s.a = 8\n"
          "struct T { @W var a: Int = 1 { didSet { print(\"d\", oldValue) } }; init(n: Int) { a = n; self.a = 3; let k = { (s: inout T) in s.a = 5 }; k(&self) } }\n"
          "print(T(n: 2).a)\n"
    },
    { .name = "observer that does not read the old value",
      .src =
          "@propertyWrapper struct Loud { var v = 1; init(wrappedValue: Int) { v = wrappedValue }; var wrappedValue: Int { get { print(\"get\"); return v } set { print(\"set\"); v = newValue } } }\n"
          "struct S { @Loud var a = 1 { didSet { print(\"did\") } }; @Loud var b = 1 { didSet { print(\"did from\", oldValue) } } }\n"
          "var s = S(); s.a = 2; s.b = 3; print(\"end\")\n"
    },
    { .name = "straight initializer", .mode = 56, .opt = true, .has = { "@storageRestrictions(initializes: _a)", "a = 1" },
      .src =
          LOGGED
          "struct S { @W var a: Int; var b: Int; init() { a = 1; a = 2; print(\"-b\"); b = 3; a = 4; self.a = 5 } }\n"
          "print(S().a)\n"
    },
    { .name = "branches in an initializer", .mode = 56,
      .src =
          LOGGED
          "struct S { @W var a: Int; init(v: Bool) { if v { a = 1 } else { a = 2 }; print(\"--\"); a = 3 } }\n"
          "struct T { @W var a: Int; init(v: Bool) { if v { a = 1 }; a = 3 } }\n"
          "struct U { @W var a: Int; var c: Int; init(v: Bool) { a = 0; if v { c = 1 }; a = 3; c = 2; a = 4 } }\n"
          "print(S(v: true).a, S(v: false).a); print(T(v: true).a, T(v: false).a); print(U(v: true).a, U(v: false).a)\n"
    },
    { .name = "switch, guard and loops in an initializer",
      .src =
          LOGGED
          "struct S { @W var a: Int; init(_ n: Int) { switch n { case 0: a = 0; case 1: a = 10; fallthrough; case 2: a = 20; default: a = n }; a += 1 } }\n"
          "print(S(0).a, S(1).a, S(2).a, S(3).a)\n"
          "struct T { @W var a: Int; var b: Int; init(n: Int) { b = 0; for i in 0..<n { if i == 1 { continue }; a = i }; a = 9 } }\n"
          "print(T(n: 3).a)\n"
          "struct U { @W var a: Int = 1; init(n: Int) { guard n > 0 else { a = 5; return }; a = n } }\n"
          "print(U(n: 2).a, U(n: 0).a)\n"
          "struct V { @W var a: Int; init(n: Int) { var i = n; while true { i += 1; if i > 3 { a = i; break } }; a = 0; repeat { a += 1 } while a < 2 } }\n"
          "print(V(n: 1).a)\n"
    },
    { .name = "failing and throwing initializers",
      .src =
          LOGGED
          "struct S { @W var a: Int; let b: Int; init?(n: Int) { b = 1; guard n > 0 else { return nil }; a = n; a = 4 } }\n"
          "print(S(n: 2)?.a as Any, S(n: 0)?.a as Any)\n"
          "enum Q: Error { case q }\n"
          "func g(_ n: Int) throws -> Int { if n < 0 { throw Q.q }; return n }\n"
          "class C { @W var a: Int; let b: Int; init(n: Int) throws { do { b = try g(n) } catch { throw Q.q }; a = n; a = 4 } }\n"
          "print(try C(n: 2).a); do { _ = try C(n: -1) } catch { print(error) }\n"
          "struct D { @W var a: Int; init(n: Int) { do { a = try g(n) } catch { a = 100 }; a += 1 } }\n"
          "print(D(n: 1).a, D(n: -1).a)\n"
    },
    { .name = "delegating initializers",
      .src =
          LOGGED
          "struct S { @W var a: Int; init(x: Int) { a = x; a += 1 }; init(y: Int) { self.init(x: y); a = 9 }; init(z: S) { self = z; a = 11 } }\n"
          "print(S(y: 2).a, S(z: S(x: 5)).a)\n"
    },
    { .name = "subclass initializers", .mode = 56,
      .src =
          LOGGED
          "class B { init() { print(\"B.init\") } }\n"
          "class C: B { @W var a: Int = 1; var b: Int; override init() { b = 1; a = 2; print(\"-s\"); super.init(); a = 3 } }\n"
          "class D: B { @W var a: Int = 1; override init() { a = 2; print(\"-e\") } }\n"
          "class F: B { @W var a: Int = 1; init(q: Int) { a = q; print(\"-e\") }; convenience init(w: Int) { self.init(q: w); a = w + 1 } }\n"
          "print(C().a, D().a, F(q: 4).a, F(w: 6).a)\n"
    },
    { .name = "protocols are no superclass",
      .src =
          LOGGED
          "protocol P { var a: Int { get set } }\n"
          "class C: P { @W var a: Int = 1; init() { a = 2 } }\n"
          "class D: CustomStringConvertible { @W var a: Int = 1; init() { a = 2 }; var description: String { \"D\\(a)\" } }\n"
          "var p: any P = C(); p.a += 1; print(p.a, D())\n"
    },
    { .name = "names that hide the property",
      .src =
          LOGGED
          "struct S { @W var a: Int; let b: Int; init(a: Int) { self.a = a; b = 1; do { var a = 3; a += 1; print(\"local\", a) }; self.a = 4 } }\n"
          "struct T { @W var a: Int; init(q: Int?) { if case .some(let a) = q { self.a = a } else { a = 0 } } }\n"
          "struct U { @W var a: Int; init(_ l: [Int]) { a = 0; for a in l { print(a) }; let f = { (a: Int) in a + 1 }; a = f(1) } }\n"
          "print(S(a: 2).a, T(q: 3).a, T(q: nil).a, U([7]).a)\n"
    },
    { .name = "if as a value in an initializer",
      .src =
          LOGGED
          "struct S { @W var a: Int; init(v: Bool) { a = if v { 1 } else { 2 }; a = if v { 3 } else { 4 } } }\n"
          "print(S(v: true).a, S(v: false).a)\n"
    },
    { .name = "calls that never return",
      .src =
          LOGGED
          "func stop() -> Never { fatalError() }\n"
          "struct S { @W var a: Int; init(n: Int) { if n > 0 { a = n } else if n < -5 { stop() } else { fatalError(\"no\") }; a = n + 1 } }\n"
          "print(S(n: 2).a)\n"
    },
    { .name = "tuple assignment to begin with",
      .src =
          LOGGED
          "struct S { @W var a: Int; @W var b: Int; init() { (a, b) = (1, 2) } }\n"
          "print(S().a)\n"
    },
    { .name = "tuple assignment later",
      .src =
          LOGGED
          "struct S { @W var a: Int; @W var b: Int; init() { a = 0; b = 0; (a, b) = (1, 2) } }\n"
          "var s = S(); (s.a, s.b) = (s.b, s.a); print(s.a, s.b)\n"
    },
    { .name = "wrapper with arguments assigned in an initializer",
      .src =
          TAGGED
          "struct S { @Tagged(\"t\") var a: Int = 1; var b: Int; init() { b = 1; a = 3 }; var tag: String { _a.tag } }\n"
          "print(S().a, S().tag)\n"
    },
    { .name = "extension initializers", .mode = 56,
      .src =
          LOGGED
          "struct S { @W var a: Int = say(\"a\", 1); var b: Int = say(\"b\", 2); @W var c: Int }\n"
          "extension S { init(z: Int) { print(\"body\"); c = z; a = 5; a = 6 }; init(y: Int) { self.init(c: y); a = 0 } }\n"
          "print(S(z: 9).c, S(y: 3).c, S(a: 1, b: 2, c: 3).b)\n"
    },
    { .name = "memberwise order of evaluation", .mode = 56, .opt = true,
      .src =
          LOGGED
          "struct S { @W var a: Int = say(\"a\", 1); var b: Int = say(\"b\", 2); @W var c: Int; let d = say(\"d\", 4); private let e = say(\"e\", 5) }\n"
          "print(\"--1\"); let s = S(a: 10, b: 20, c: 30); print(\"--2\"); let t = S(c: 3); print(s.a, t.a, s.d, t.b)\n"
    },
    { .name = "memberwise with private properties",
      .src =
          LOGGED
          "struct S { @W private var a: Int = 1; var b: Int = 2; func sum() -> Int { a + b } }\n"
          "struct T { @W var a: Int = 1; private var b: Int = 2; var c: Int = 3; func all() -> Int { a + b + c }; static func full() -> T { T(a: 1, b: 1, c: 1) } }\n"
          "print(S(b: 4).sum(), T(a: 5, c: 6).all(), T.full().all())\n"
    },
    { .name = "memberwise with functions, lazy and references",
      .src =
          LOGGED
          "class Ref { }\n"
          "typealias Op = (Int) -> Int\n"
          "struct S { @W var a: Int = 1; var f: () -> Int; var g: Op = { $0 }; lazy var m: Int = say(\"m\", 4); weak var r: Ref?; let k: Int? }\n"
          "let ref = Ref(); var s = S(f: { 3 }, r: ref, k: nil); print(s.f(), s.g(2), s.m, s.r === ref)\n"
          "var t = S(a: 2, f: { 1 }, m: 9, k: 1); print(t.m, t.k as Any)\n"
    },
    { .name = "memberwise as a function value",
      .src =
          LOGGED
          "struct S { @W var a: Int = 1; var b: String = \"\" }\n"
          "let g = S.init(a:b:); let h: () -> S = S.init; print(type(of: g), g(4, \"x\").a, h().a)\n"
          "protocol D { init() }; extension S: D {}; func make<T: D>(_: T.Type) -> T { T() }; print(make(S.self).b.isEmpty)\n"
    },
    { .name = "generic owner", .mode = 56, .has = { "W<[T]>" },
      .src =
          LOGGED
          "struct Stack<T: Equatable> { @W var items: [T] = []; @W var last: T?; mutating func push(_ t: T) { items.append(t); last = t } }\n"
          "var s = Stack<Int>(); s.push(3); s.push(4); print(s.items, s.last as Any)\n"
          "class Pair<A, B> where B: Hashable { @W var a: A; @W var b: B; init(_ a: A, _ b: B) { self.a = a; self.b = b } }\n"
          "let p = Pair(\"x\", 2); p.a = \"y\"; print(p.a, p.b)\n"
    },
    { .name = "nested wrapper type and alias",
      .src =
          "enum Kit { @propertyWrapper struct Up { var v = \"\"; var wrappedValue: String { get { v } set { v = newValue.uppercased() } }; init(wrappedValue: String) { v = wrappedValue.uppercased() } } }\n"
          "typealias Caps = Kit.Up\n"
          "struct S { @Kit.Up var a = \"abc\"; @Caps var b: String = \"def\"; struct In { @Kit.Up var c = \"in\" } }\n"
          "var s = S(); s.a += \"x\"; print(s.a, s.b, S.In().c)\n"
    },
    { .name = "nested types and extensions",
      .src =
          LOGGED
          "struct Out { @W var a: Int = 1; struct In { @W var b: Int; private struct Deep { @W var c: Int = 3 }; func deep() -> Int { Deep(c: 4).c } } }\n"
          "extension Out { struct More { @W var d: Int = 5 }; func twice() -> Int { a * 2 } }\n"
          "extension Out.In { init(two: Int) { b = two; b = two * 2 } }\n"
          "print(Out(a: 2).twice(), Out.In(b: 3).deep(), Out.In(two: 4).b, Out.More().d)\n"
    },
    { .name = "local variables", .mode = 56, .opt = true, .has = { "var _a" },
      .src =
          LOGGED
          EMPTY
          "func t(_ v: Bool) { @W var a: Int; if v { a = 1 } else { a = 2 }; a = 3; print(a, $a.wrappedValue)\n"
          "  @E var c: Int; print(\"c\"); c = 3; print(c); @W var n: Int?; print(n as Any)\n"
          "  @W var b = 5; b += 1; let k = { b = 10 }; k(); print(b, _b.wrappedValue) }\n"
          "t(true); t(false)\n"
    },
    { .name = "local variables in nested places",
      .src =
          LOGGED
          "func t(_ n: Int) -> [Int] { var out: [Int] = []\n"
          "  for i in 0..<n { @W var a: Int = i; a += 1; out.append(a) }\n"
          "  let f = { (x: Int) -> Int in @W var a: Int = x; a *= 2; return a }\n"
          "  switch n { case 2: @W var q = 8; out.append(q); default: break }\n"
          "  defer { @W var z = 0; z = 1; print(\"defer\", z) }\n"
          "  if n > 0 { @W var a: Int; a = f(n); out.append(a) }\n"
          "  return out }\n"
          "print(t(2))\n"
          "struct S { var x: Int { @W var a = 4; a += 1; return a }; subscript(i: Int) -> Int { get { @W var a = i; return a } } }\n"
          "print(S().x, S()[3])\n"
    },
    { .name = "function parameters", .mode = 56, .opt = true, .hasnt = { "@W" },
      .src =
          FIXED
          "func say(_ s: String, _ v: Int) -> Int { print(\"eval\", s); return v }\n"
          "func g(@Fixed x: Int, y: Int, @Fixed _ z: Int = say(\"z\", 3)) -> Int { print(\"in\", x, y); return x + _x.wrappedValue + z }\n"
          "print(g(x: say(\"x\", 1), y: say(\"y\", 2)), g(x: 1, y: 1, 1))\n"
          "func one(@Fixed a: Int) -> Int { a * 2 }\n"
          "func none(@Fixed a: Int) { print(a) }\n"
          "struct S { let v: Int; init(@Fixed v: Int) { self.v = v }; func m(@Fixed of n: Int) -> Int { n + v } }\n"
          "print(one(a: 4), S(v: 2).m(of: 3)); none(a: 1)\n"
    },
    { .name = "parameter with a class wrapper",
      .src =
          BOXED
          "func g(@Box x: Int) -> Int { x += 5; defer { print(\"leaving\", x) }; return x }\n"
          "print(g(x: 1))\n"
    },
    { .name = "parameter with arguments",
      .src =
          "@propertyWrapper struct Least { let v: Int; let m: Int; init(wrappedValue: Int, _ m: Int) { v = wrappedValue; self.m = m }; var wrappedValue: Int { max(v, m) } }\n"
          "func g(@Least(3) x: Int) -> Int { x }\n"
          "print(g(x: 1), g(x: 9))\n"
    },
    { .name = "parameter that callers wrap", .refuse = "made by the callers",
      .src =
          BOTH
          "func g(@Both x: Int) -> Int { x }\n"
          "print(g(x: 1), g($x: Both(wrappedValue: 2)))\n"
    },
    { .name = "private function with a parameter that has a projection",
      .src =
          BOTH
          "private func g(_ y: Int, @Both x: Int) -> Int { print(\"in\"); return x + y + $x.wrappedValue }\n"
          "print(g(1, x: 1))\n"
    },
    { .name = "closure parameters",
      .src =
          BOTH
          "let f: (Int) -> Int = { (@Both x: Int) -> Int in x + 1 }\n"
          "print(f(1))\n"
          "let g: (Both<Int>) -> Int = { ($x: Both<Int>) -> Int in x + $x.wrappedValue }\n"
          "print(g(Both(wrappedValue: 4)))\n"
    },
    { .name = "closure parameter of an unknown type", .refuse = "closure",
      .src =
          BOTH
          "func use(_ f: (Both<Int>) -> Int) -> Int { f(Both(wrappedValue: 2)) }\n"
          "print(use { $x in x })\n"
    },
    { .name = "enclosing instance", .mode = 56, .opt = true, .has = { "_enclosingInstance: self", "\\C.a" },
      .src =
          OWNED
          "class C { @Owned var a: Int = 1; @Owned var b: [Int]; init() { b = [1]; b = [2] } }\n"
          "class D: C { @Owned var d = \"d\" }\n"
          "let c = C(); c.a += 1; c.b.append(3); print(c.a, c.b); let d = D(); d.a = 4; d.d += \"e\"; print(d.d)\n"
          "class G<T> { @Owned var a: T; init(_ t: T) { a = t; a = t } }\n"
          "let g = G(4); g.a = 3; print(g.a)\n"
    },
    { .name = "enclosing instance around another wrapper", .refuse = "enclosing instance", .skip_original = true,
      .src =
          OWNED
          LOGGED
          "class C { @Owned @W var a: Int = 1 }\n"
          "print(C().a)\n"
    },
    { .name = "equatable, hashable and reflection", .mode = 56,
      .src =
          LOGGED
          "extension W: Equatable where T: Equatable { static func == (a: W, b: W) -> Bool { print(\"==\"); return a.wrappedValue == b.wrappedValue } }\n"
          "extension W: Hashable where T: Hashable { func hash(into h: inout Hasher) { print(\"hash\"); wrappedValue.hash(into: &h) } }\n"
          "struct S: Hashable { var b: Int; @W var a: Int; var c = 1 }\n"
          "print(S(b: 1, a: 2) == S(b: 1, a: 2), S(b: 1, a: 2) == S(b: 1, a: 3), Set([S(b: 1, a: 2)]).count)\n"
          "print(Mirror(reflecting: S(b: 1, a: 2)).children.map { $0.label! }, MemoryLayout<S>.size)\n"
    },
    { .name = "codable", .mode = 56, .has = { "enum CodingKeys" },
      .src =
          "import Foundation\n"
          KEPT
          "enum Kind: String, Codable { case one, two }\n"
          "struct S: Codable { @Kept var a: Int = 1; var b: Int = 2; @Kept var c: String; @Kept var k: Kind = .one; init(c: String) { self.c = c }; init() { c = \"none\" } }\n"
          "struct M: Codable { @Kept var x: Kind = .two; var y = 1 }\n"
          "struct Other: Encodable { let z: Int; enum CodingKeys: String, CodingKey { case z = \"zed\" }; func encode(to e: Encoder) throws { var c = e.container(keyedBy: CodingKeys.self); try c.encode(z, forKey: .z) } }\n"
          "let s = try JSONDecoder().decode(S.self, from: Data(#\"{\"a\": 4, \"b\": 5, \"c\": \"q\", \"k\": \"two\"}\"#.utf8))\n"
          "let e = JSONEncoder(); e.outputFormatting = .sortedKeys; print(String(decoding: try e.encode(s), as: UTF8.self))\n"
          "print(String(decoding: try e.encode(M()), as: UTF8.self), String(decoding: try e.encode(Other(z: 1)), as: UTF8.self), M(x: .one).x)\n"
          "do { _ = try JSONDecoder().decode(S.self, from: Data(#\"{\"a\": 4, \"b\": 5}\"#.utf8)) } catch DecodingError.keyNotFound(let k, _) { print(k.stringValue) }\n"
    },
    { .name = "codable with own keys",
      .src =
          "import Foundation\n"
          LOGGED
          "extension W: Codable where T: Codable { init(from d: Decoder) throws { self.init(wrappedValue: try T(from: d)) }; func encode(to e: Encoder) throws { try wrappedValue.encode(to: e) } }\n"
          "struct S: Codable { @W var a: Int; @W var c: String; enum CodingKeys: String, CodingKey { case a = \"alpha\", c } }\n"
          "let s = try JSONDecoder().decode(S.self, from: Data(#\"{\"alpha\": 4, \"c\": \"q\"}\"#.utf8))\n"
          "let e = JSONEncoder(); e.outputFormatting = .sortedKeys; print(String(decoding: try e.encode(s), as: UTF8.self))\n"
    },
    { .name = "codable with a lazy property", .mode = 56, .has = { "enum CodingKeys" }, .hasnt = { "case _a = \"a\", b, l" },
      .src =
          "import Foundation\n"
          KEPT
          "struct S: Codable { @Kept var a: Int = 1; lazy var l: Int = 7; var b = 2; lazy var m: [Int] = [a] }\n"
          "final class C: Codable { @Kept var a: Int = 3; lazy var l: String = \"x\" }\n"
          "let e = JSONEncoder(); e.outputFormatting = .sortedKeys\n"
          "var s = try JSONDecoder().decode(S.self, from: Data(#\"{\"a\": 4, \"b\": 5, \"l\": 9}\"#.utf8)); _ = s.l\n"
          "print(String(decoding: try e.encode(s), as: UTF8.self), s.l, s.m)\n"
          "let c = C(); c.l = \"y\"; print(String(decoding: try e.encode(c), as: UTF8.self))\n"
    },
    { .name = "codable keys of several types",
      .src =
          "import Foundation\n"
          KEPT
          "struct A: Codable { @Kept var a: Int = 1 }\n"
          "struct Own { var z = 1; enum CodingKeys: String, CodingKey { case z = \"zed\" }; var key: String { CodingKeys.z.stringValue } }\n"
          "extension Own { func more() -> CodingKeys { .z }; struct In: Codable { @Kept var i: Int = 2 } }\n"
          "struct B: Codable { @Kept var b: Int = 3 }\n"
          "let e = JSONEncoder()\n"
          "print(String(decoding: try e.encode(A()), as: UTF8.self), String(decoding: try e.encode(B()), as: UTF8.self), Own().key, Own().more())\n"
          "print(String(decoding: try e.encode(Own.In()), as: UTF8.self))\n"
    },
    { .name = "codable keys used in an extension",
      .src =
          "import Foundation\n"
          KEPT
          "enum N { struct S: Codable { @Kept var a: Int = 1 } }\n"
          "struct T: Codable { @Kept var a: Int = 1 }\n"
          "extension N.S { static var key: String { CodingKeys.a.stringValue } }\n"
          "print(N.S.key)\n"
    },
    { .name = "codable keys used by name",
      .src =
          "import Foundation\n"
          LOGGED
          "extension W: Codable where T: Codable { init(from d: Decoder) throws { self.init(wrappedValue: try T(from: d)) }; func encode(to e: Encoder) throws { try wrappedValue.encode(to: e) } }\n"
          "struct S: Encodable { @W var a: Int; static var key: String { CodingKeys.a.stringValue } }\n"
          "print(S.key)\n"
    },
    { .name = "access levels", .has = { "private(set)" },
      .src =
          LOGGED
          "@propertyWrapper public struct Pub<T> { public var wrappedValue: T; public init(wrappedValue: T) { self.wrappedValue = wrappedValue }; public var projectedValue: Int { get { 1 } set { print(\"p\", newValue) } } }\n"
          "public struct S { @Pub public private(set) var a: Int = 1; @W fileprivate var b = 2; @W internal var c = 3; public init() {}; mutating func up() { a += 1 } }\n"
          "open class C { @Pub open var a: Int = 1; public init() {} }\n"
          "class D: C { override var a: Int { get { super.a * 2 } set { super.a = newValue } } }\n"
          "var s = S(); s.up(); print(s.a, s.b, s.c); let d = D(); d.a = 4; print(d.a)\n"
    },
    { .name = "main actor", .mode = 56,
      .src =
          LOGGED
          "@MainActor struct S { @W var a: Int = 1; var b = 2; mutating func f() { a += b } }\n"
          "@MainActor final class M { @W var n: Int; init(n: Int) { self.n = n }; func up() async -> Int { n += 1; await Task.yield(); return n } }\n"
          "@MainActor func go() async { var s = S(a: 5); s.f(); print(s.a, await M(n: 1).up()) }\n"
          "await go()\n"
    },
    { .name = "wrapper isolated to a global actor", .mode = 56,
      .src =
          "@MainActor @propertyWrapper struct Ui { var v = 1; init() {}; var wrappedValue: Int { get { v } set { v = newValue } }; var projectedValue: Int { v * 10 } }\n"
          "class C { @Ui var a; @MainActor func f() -> Int { a += 1; return a + $a } ; @MainActor init() {} }\n"
          "@MainActor func go() { print(C().f()) }\n"
          "await go()\n"
    },
    { .name = "wrapper value actor inference in mode 5", .mode = 5,
      .src =
          "@globalActor actor OtherActor { static let shared = OtherActor() }\n"
          "@propertyWrapper struct ValOnly { var v = 0; init(wrappedValue: Int = 0) { v = wrappedValue }; @MainActor var wrappedValue: Int { get { v } set { v = newValue } } }\n"
          "@propertyWrapper struct OtherOnly { var v = 0; init(wrappedValue: Int = 0) { v = wrappedValue }; @OtherActor var wrappedValue: Int { get { v } set { v = newValue } } }\n"
          "@propertyWrapper struct SplitProj { var v = 0; init(wrappedValue: Int = 0) { v = wrappedValue }; @MainActor var wrappedValue: Int { get { v } set { v = newValue } }; var projectedValue: Int { v } }\n"
          "struct SVal { @ValOnly var x = 1; func f() -> Int { 10 } }\n"
          "struct SStat { @ValOnly static var x = 1; func f() -> Int { 20 } }\n"
          "struct SSplit { @SplitProj var x = 1; func f() -> Int { 30 } }\n"
          "struct SConflict { @ValOnly var a = 1; @OtherOnly var b = 2; func f() -> Int { 40 } }\n"
          "func name<T>(_ v: T) -> String { \"\\(T.self)\" }\n"
          "@MainActor func go() {\n"
          "  print(name(SVal().f).contains(\"MainActor\"), name(SStat().f).contains(\"MainActor\"),\n"
          "        name(SSplit().f).contains(\"MainActor\"), name(SConflict().f).contains(\"MainActor\"))\n"
          "}\n"
          "await go()\n"
    },
    { .name = "availability and other attributes", .has = { "@available" },
      .src =
          LOGGED
          "struct S { @available(macOS 12, *) @W var a: Int = 1; @W @available(*, deprecated) var b: Int = 2 }\n"
          "print(S().a)\n"
    },
    { .name = "conditional compilation", .mode = 5,
      .src =
          LOGGED
          "struct S {\n"
          "  #if DEBUG_X\n"
          "  @W static var a: Int = 1\n"
          "  #else\n"
          "  @W static var a: Int = 2\n"
          "  #endif\n"
          "}\n"
          "S.a += 1; print(S.a)\n"
    },
    { .name = "conditional compilation in bodies",
      .src =
          LOGGED
          "struct S { @W var a: Int = 1; func g() -> Int {\n"
          "  #if os(macOS)\n"
          "  @W var q = 4\n"
          "  q += a\n"
          "  return q\n"
          "  #else\n"
          "  return 0\n"
          "  #endif\n"
          "} }\n"
          "print(S().g())\n"
    },
    { .name = "stored property in a condition", .refuse = "#if",
      .src =
          LOGGED
          "struct S { @W var a: Int = 1\n"
          "  #if os(macOS)\n"
          "  var b = 2\n"
          "  #endif\n"
          "}\n"
          "print(S().a)\n"
    },
    { .name = "escaped names",
      .src =
          LOGGED
          "struct S { @W var `class`: Int = 1; @W var `default`: String; init(d: String) { `default` = d; self.class = 2 } }\n"
          "var s = S(d: \"q\"); s.class += 1; print(s.class, s.default, s.$class.wrappedValue)\n"
    },
    { .name = "key paths and inout",
      .src =
          LOGGED
          "struct S { @W var a: Int = 1; @W var l = [3, 1, 2] }\n"
          "func inc(_ x: inout Int) { x += 1 }\n"
          "var s = S(); inc(&s.a); s[keyPath: \\.a] = 8; inc(&s[keyPath: \\S.a]); s.l.sort(); print(s.a, s.l, s[keyPath: \\.$a].wrappedValue, [s, s].map(\\.a))\n"
    },
    { .name = "wrapper with constraints",
      .src =
          "@propertyWrapper struct Sorted<C: MutableCollection & RandomAccessCollection> where C.Element: Comparable { var c: C; init(wrappedValue: C) { c = wrappedValue; c.sort() }; var wrappedValue: C { get { c } set { c = newValue; c.sort() } } }\n"
          "struct S { @Sorted var a: [Int] = [3, 1]; @Sorted var b: [String] }\n"
          "var s = S(b: [\"b\", \"a\"]); s.a.append(2); print(s.a, s.b)\n"
    },
    { .name = "wrapped type inside the wrapper",
      .src =
          "@propertyWrapper struct Maybe<T> { var v: T?; init(wrappedValue: T?) { v = wrappedValue }; var wrappedValue: T? { get { v } set { v = newValue } }; var projectedValue: Bool { v != nil } }\n"
          "struct S { @Maybe var a: Int? = 3; @Maybe var b: String? }\n"
          "var s = S(); print(s.a as Any, s.$a, s.b as Any, s.$b); s.a = nil; print(s.$a)\n"
          "let t = S(a: nil, b: \"x\"); print(t.$a, t.$b)\n"
    },
    { .name = "closures in values",
      .src =
          LOGGED
          "struct S { @W var make: (Int) -> Int = { $0 + 1 }; @W var words: [String] = [\"a\", \"b\"].map { $0.uppercased() } }\n"
          "var s = S(); print(s.make(1), s.words); s.make = { $0 * 10 }; print(s.make(2)); print(S(make: { _ in 0 }).make(5))\n"
    },
    { .name = "struct without wrapped parameters stays implicit", .hasnt = { "init(b" },
      .src =
          LOGGED
          "struct S { @W private var a = 1; var b: Int; mutating func up() -> Int { a += b; return a } }\n"
          "var s = S(b: 3); print(s.up())\n"
    },
    { .name = "property that conforms to a requirement",
      .src =
          LOGGED
          "protocol HasA { var a: Int { get set } }\n"
          "struct S: HasA { @W var a: Int = 1 }\n"
          "func set<T: HasA>(_ t: inout T) { t.a += 5 }\n"
          "var s = S(); set(&s); print(s.a)\n"
    },
    { .name = "top level", .refuse = "top-level code", .skip_original = true,
      .src =
          LOGGED
          "@W var a = 1\n"
          "print(a)\n"
    },
    { .name = "unknown wrapper", .refuse = "not known", .skip_original = true,
      .src =
          "struct S { @Nowhere var a = 1 }\n"
          "print(S().a)\n"
    },
    { .name = "lazy, weak and computed", .refuse = "modifier", .skip_original = true,
      .src =
          LOGGED
          "struct S { @W lazy var a = 1 }\n"
    },
    { .name = "opaque type", .refuse = "opaque", .skip_original = true,
      .src =
          FIXED
          "struct S { @Fixed var a: some Equatable = 3 }\n"
          "print(1)\n"
    },
    { .name = "nothing to do", .untouched = true,
      .src =
          "@MainActor final class S { @available(*, deprecated) var a = 1; lazy var b = 2; func f(_ x: @escaping () -> Void) {} }\n"
          "print(\"ok\")\n"
    },
    { .name = "async and throws", .mode = 56,
      .src =
          LOGGED
          "actor Log { var lines = [String](); func add(_ s: String) { lines.append(s) } }\n"
          "struct Job: Sendable { @W2 var n: Int = 1 }\n"
          "@propertyWrapper struct W2<T: Sendable>: Sendable { var wrappedValue: T }\n"
          "func run(_ j: Job, _ log: Log) async throws -> Int { @W var total: Int = 0; for i in 0..<3 { await log.add(\"\\(i)\"); total += j.n }; if total > 100 { throw CancellationError() }; return total }\n"
          "let log = Log(); print(try await run(Job(n: 4), log), await log.lines)\n"
    },
    { .name = "codable with a first value that is computed", .refuse = "init(from:)",
      .src =
          "import Foundation\n"
          KEPT
          "func one() -> Int { print(\"one\"); return 1 }\n"
          "struct S: Codable { @Kept var a: Int = one() }\n"
          "print(S().a)\n"
    },
    { .name = "literals of a type of the program", .mode = 56,
      .src =
          LOGGED
          "struct Money: ExpressibleByIntegerLiteral { let v: Int; init(integerLiteral v: Int) { print(\"Money\", v); self.v = v } }\n"
          "struct S { @W var a: Int = 1; var m: Money = 5; @W var n: Money = 6 }\n"
          "print(\"--\"); let s = S(a: 2); print(s.m.v, s.n.v); print(\"--\"); print(S(m: 7, n: 8).m.v, S().n.v)\n"
    },
    { .name = "source places in a first value", .refuse = "#line",
      .src =
          LOGGED
          "struct S { @W var a: Int = #line }\n"
          "print(S().a > 0)\n"
    },
    { .name = "extension parameter that hides a name", .refuse = "first value of a property",
      .src =
          LOGGED
          "struct S { @W var a: Int = say(\"a\", 1) }\n"
          "extension S { init(say: Int) { a = say } }\n"
          "print(S(say: 3).a)\n"
    },
    { .name = "override of a wrapped property",
      .src =
          LOGGED
          "class B { @W var a: Int = 1; func up() { a += 1 } }\n"
          "class C: B { override var a: Int { didSet { print(\"C did\", a) } } }\n"
          "let c = C(); c.up(); c.a = 5; print(c.a)\n"
    },
    { .name = "labeled loops and defer in an initializer",
      .src =
          LOGGED
          "struct S { @W var a: Int; let b: Int; init(n: Int) { defer { print(\"leaving\") }\n"
          "  outer: for i in 0..<n { for j in 0..<n { if i + j == 2 { break outer } } }\n"
          "  b = n; check: if n > 1 { if n > 2 { a = 30; break check }; a = 20 } else { a = 10 }\n"
          "  a += 1 } }\n"
          "print(S(n: 1).a, S(n: 2).a, S(n: 3).a)\n"
    },
    { .name = "defer that assigns in an initializer",
      .src =
          LOGGED
          "struct S { @W var a: Int = 7; init() { defer { a = 1 }; print(\"first\") } }\n"
          "print(S().a)\n"
    },
    { .name = "strict concurrency with sendable wrapper",
      .src =
          "@propertyWrapper struct Kind<T: Sendable>: Sendable { var wrappedValue: T; init(wrappedValue: T) { self.wrappedValue = wrappedValue } }\n"
          "struct S: Sendable { @Kind var a: Int = 1; @Kind var b: [String] }\n"
          "let s = S(b: [\"q\"]); let t = Task.detached { s.a + s.b.count }; print(await t.value)\n"
    },
    { .name = "wrapped types of every shape", .mode = 56,
      .src =
          LOGGED
          "protocol Shape { var sides: Int { get } }\n"
          "struct Sq: Shape { let sides = 4 }\n"
          "struct S { @W var pair: (x: Int, y: Int) = (1, 2); @W var any: any Shape = Sq(); @W var dict: [String: [Int]] = [\"a\": [1]]; @W var meta: Sq.Type = Sq.self\n"
          "  @W var f: (Int, Int) -> Int = { $0 + $1 }; @W var o: Int?? = .some(nil); @W var opt: Optional<Int> = 3; @W var u: Int! = 4; @W var set: Set<Int> = [1] }\n"
          "var s = S(); s.pair.x += 5; s.dict[\"a\"]?.append(2); s.set.insert(1)\n"
          "print(s.pair, s.any.sides, s.dict[\"a\"]!, s.meta, s.f(2, 3), s.o as Any, s.opt!, s.u + 1, s.set)\n"
    },
    { .name = "local types and functions", .mode = 56,
      .src =
          LOGGED
          FIXED
          "func outer(_ k: Int) -> Int { struct In { @W var a: Int; var b = 2 }; let v = In(a: k, b: 3)\n"
          "  func add(@Fixed _ x: Int, to y: Int = 1) -> Int { x + y }; return add(v.a, to: v.b) + add(1) }\n"
          "print(outer(4))\n"
    },
    { .name = "parameters with generics, async and throws", .mode = 56, .opt = true,
      .src =
          FIXED
          "enum Bad: Error { case bad }\n"
          "func pick<T: Comparable>(@Fixed a: T, @Fixed b: T) -> T where T: Hashable { a < b ? b : a }\n"
          "func risky(@Fixed n: Int) async throws -> Int { if n < 0 { throw Bad.bad }; await Task.yield(); return n }\n"
          "func each(@Fixed n: Int, _ f: (Int) throws -> Int) rethrows -> Int { try f(n) }\n"
          "func early(@Fixed n: Int?) -> Int { guard let n = n else { return -1 }; defer { print(\"n\", n) }; return n }\n"
          "func shadow(@Fixed n: Int) -> Int { let n = n + 1; do { let n = 100; _ = n }; return n }\n"
          "func choose(@Fixed n: Int) -> String { if n > 0 { \"pos\" } else { \"neg\" } }\n"
          "func sw(@Fixed n: Int) -> String { switch n { case 0: return \"zero\"; default: return \"more\" } }\n"
          "print(pick(a: 1, b: 2), try await risky(n: 3), each(n: 4) { $0 * 2 }, shadow(n: 1), early(n: nil), early(n: 5), choose(n: 1), choose(n: -1), sw(n: 0), sw(n: 5))\n"
          "do { _ = try await risky(n: -1) } catch { print(error) }\n"
    },
    { .name = "several wrappers on one parameter",
      .src =
          FIXED
          "@propertyWrapper struct Twice { let v: Int; init(wrappedValue: Int) { v = wrappedValue }; var wrappedValue: Int { v * 2 } }\n"
          "func g(@Fixed @Twice n: Int) -> Int { n }\n"
          "print(g(n: 4))\n"
    },
    { .name = "only private members",
      .src =
          LOGGED
          "struct S { @W private var a: Int; private var b = 2; static func make() -> S { S(a: 1, b: 5) }; func sum() -> Int { a + b } }\n"
          "print(S.make().sum())\n"
          "struct T { fileprivate var x = 1; @W fileprivate var y: Int; private let z = 3 }\n"
          "print(T(x: 4, y: 5).y, T(y: 6).x)\n"
    },
    { .name = "memberwise used by an extension", .mode = 5,
      .src =
          LOGGED
          "struct S { @W var a: Int = say(\"a\", 1); var b: Int = say(\"b\", 2) }\n"
          "extension S { init(sum: Int) { self.init(a: sum / 2, b: sum - sum / 2) }; static let one = S(a: 1, b: 1) }\n"
          "print(S(sum: 9).b, S.one.a)\n"
    },
    { .name = "first values that name static members",
      .src =
          LOGGED
          "struct S { static let start = 7; static func next(_ n: Int) -> Int { print(\"next\", n); return n + 1 }; @W var a: Int = S.start; @W var b: Int = S.next(1); var c: Int = Self.next(5) }\n"
          "print(\"--\"); let s = S(b: 3); print(s.a, s.b, s.c)\n"
    },
    { .name = "an old value that goes before the new wrapper is made", .mode = 56, .opt = true,
      .src =
          "@propertyWrapper struct Hold<T> { var wrappedValue: T; init(wrappedValue: T) { print(\"hold\"); self.wrappedValue = wrappedValue } }\n"
          "final class Obj { let n: Int; init(_ n: Int) { self.n = n; print(\"new\", n) }; deinit { print(\"gone\", n) } }\n"
          "struct S { @Hold var o: Obj; var k: Int; init() { o = Obj(1); o = Obj(2); k = 0 } }\n"
          "print(S().o.n)\n"
    },
    { .name = "replaced in a loop",
      .src =
          "@propertyWrapper struct Hold<T> { var wrappedValue: T; init(wrappedValue: T) { print(\"hold\"); self.wrappedValue = wrappedValue } }\n"
          "final class Obj { let n: Int; init(_ n: Int) { self.n = n; print(\"new\", n) }; deinit { print(\"gone\", n) } }\n"
          "struct S { @Hold var o: Obj; var k: Int; init() { repeat { o = Obj(1) } while Bool.random() && false; k = 0 } }\n"
          "print(S().o.n)\n"
    },
    { .name = "init accessors: paths", .mode = 56, .opt = true,
      .src =
          TRACED
          "struct A { @V var x: Int; var y: Int; init(_ c: Bool) { if c { x = say(1) }; x = say(2); y = 3; x = say(4) } }\n"
          "struct B { @V var x: Int; var y: Int; init(_ c: Bool) { x = 1; if c { y = 1 }; x = say(2); y = 3 } }\n"
          "struct C { @V var x: Int; var y: Int; init() { x = 0; for i in 1...2 { x = say(i) }; y = 3; for i in 3...4 { x = say(i) } } }\n"
          "struct D { @V var x: Int; var y: Int; init(_ n: Int) { switch n { case 0: x = 1; y = 2; case 1: x = 5; x = 6; y = 7; default: y = 1; x = 3; x = 4 } } }\n"
          "struct E { @V var x: Int; var y: Int; init() { let u: () = (x = say(1)); _ = u; y = 0 } }\n"
          "print(A(true).x, A(false).x); print(B(true).x, B(false).x); print(C().x); print(D(0).x, D(1).x, D(2).x); print(E().x)\n"
    },
    { .name = "init accessors: a condition around it",
      .src =
          TRACED
          "struct S { @V var x: Int; var y: Int; init() {\n"
          "  #if os(macOS)\n"
          "  x = say(1)\n"
          "  #else\n"
          "  x = say(2)\n"
          "  #endif\n"
          "  y = 0; x = say(3) } }\n"
          "print(S().x)\n"
    },
    { .name = "init accessors: a call that may not return",
      .src =
          TRACED
          "class Q { func stop() -> Never { fatalError() } }\n"
          "struct S { @V var x: Int; var y: Int; init(_ c: Bool, _ q: Q) { if c { y = 1 } else { q.stop() }; x = say(1); x = say(2) } }\n"
          "print(S(true, Q()).x)\n"
    },
    { .name = "init accessors: classes", .mode = 56,
      .src =
          TRACED
          "class B { init() { print(\"B\") } }\n"
          "class C: B { @V var x: Int; @V var d: Int = 7; override init() { x = say(1); d = say(2); super.init(); x = say(3); d = say(4) } }\n"
          "class U: Unknown { @V var x: Int; init(n: Int) { x = say(n); super.init(); x = say(2) } }\n"
          "typealias Unknown = B\n"
          "struct Bad: Error {}\n"
          "final class T { @V var x: Int; var y: Int; init(_ c: Bool) throws { x = say(1); if c { throw Bad() }; y = 1; x = say(2); if !c { throw Bad() } } }\n"
          "final class F { @V var x: Int; var y: Int; init?(_ c: Bool) { x = say(1); if c { return nil }; y = 1; x = say(2) } }\n"
          "actor K { @V var x: Int; var y: Int; init() async { x = say(1); y = 1; x = say(2) }; func get() -> Int { x } }\n"
          "print(C().x, U(n: 9).x); do { _ = try T(true) } catch { print(\"1\") }; do { _ = try T(false) } catch { print(\"2\") }\n"
          "print(F(true) == nil, F(false)!.x); let k = await K(); print(await k.get())\n"
    },
    { .name = "init accessors: object of another language and overrides",
      .src =
          "import Foundation\n"
          TRACED
          "class C: NSObject { @V @objc dynamic var x: Int; var y: Int; override init() { x = say(1); y = 0; super.init(); x = say(2) } }\n"
          "class B { @V var x: Int; init() { x = say(1); x = say(2) } }\n"
          "class D: B { override var x: Int { get { super.x } set { print(\"over\", newValue); super.x = newValue } }; override init() { super.init(); x = say(3) } }\n"
          "print(C().x, D().x)\n"
    },
    { .name = "init accessors: arguments and several wrappers", .mode = 56,
      .src =
          TRACED
          TAGGED
          "func tag() -> String { print(\"tag\"); return \"t\" }\n"
          "struct S { @Tagged(tag()) var x: Int = say(9); var y: Int; init() { x = say(1); y = 0; x = say(2) } }\n"
          "struct T { @Tagged(\"o\") @V var x: Int = 3; @V var z: Int?; var y: Int; init() { x = say(1); z = 5; y = 0; x = say(2) } }\n"
          "struct O { @V var x: Int { didSet { print(\"obs\", oldValue, x) } }; var y: Int; init() { x = say(1); y = 0; x = say(2) } }\n"
          "print(S().x, T().x, T().z!, O().x)\n"
    },
    { .name = "init accessors: only arguments",
      .src =
          TRACED
          "@propertyWrapper struct Low { var wrappedValue: Int { didSet { print(\"did\", wrappedValue) } }; let low: Int\n"
          "  init(low: Int) { print(\"low\", low); wrappedValue = low; self.low = low }\n"
          "  init(wrappedValue: Int, low: Int) { print(\"both\"); self.wrappedValue = wrappedValue; self.low = low } }\n"
          "struct S { @Low(low: say(3)) var x: Int; init(q: Int) { x = say(q); x = say(2) } }\n"
          "print(S(q: 1).x)\n"
    },
    { .name = "init accessors: extensions and the implicit initializer", .mode = 56,
      .src =
          TRACED
          "struct S { @V var x: Int; var y: Int }\n"
          "extension S { init(e: Int) { x = say(e); y = 1; x = say(2) }; init(o: S) { self = o; x = say(9) } }\n"
          "print(S(e: 4).x, S(x: 5, y: 6).x, S(o: S(e: 7)).x)\n"
          "struct P { @V private var x: Int = 4; var y: Int; var z: Int { x } }\n"
          "print(P(y: 5).z)\n"
          "struct R { @V private var x: Int = 4; var y: Int; var z: Int { x } }\n"
          "extension R { init(e: Int) { x = say(e); y = 1; x = say(2) } }\n"
          "print(R(y: 5).z, R(e: 6).z)\n"
          "struct N { @V private var x: Int = 4; var z: Int { x } }\n"
          "extension N { init(e: Int) { x = say(e) } }\n"
          "print(N().z, N(e: 6).z)\n"
          "struct G<Q> { @V var x: Q; var y: Q; init(_ q: Q) { x = q; y = q; x = q } }\n"
          "print(G(\"q\").x)\n"
    },
    { .name = "local variable: first value in a tuple", .refuse = "part of a tuple",
      .src =
          TRACED
          "func f() { @V var x: Int; let y: Int; (x, y) = (1, 2); print(x, y) }\n"
          "f()\n"
    },
    { .name = "local variable: first value in a defer", .refuse = "defer", .skip_original = true,
      .src =
          TRACED
          "func f() { @V var x: Int; defer { x = 1 } }\n"
          "f()\n"
    },
    { .name = "local variable: paths", .mode = 56,
      .src =
          TRACED
          "func f(_ c: Bool) { @V var x: Int; if c { x = say(1) } else { x = say(2); x = say(3) }; x = say(4); print(x) }\n"
          "f(true); f(false)\n"
          "func g(_ n: Int) { @V var x: Int; switch n { case 0: return; case 1: x = say(1); default: fatalError() }; x += say(5); print(x) }\n"
          "g(0); g(1)\n"
    },
    { .name = "lifetime with a wrapper that only stores", .mode = 56, .opt = true,
      .src =
          "@propertyWrapper struct Hold<T> { var wrappedValue: T; init(wrappedValue: T) { self.wrappedValue = wrappedValue } }\n"
          "final class Obj { let n: Int; init(_ n: Int) { self.n = n; print(\"new\", n) }; deinit { print(\"gone\", n) } }\n"
          "struct S { @Hold var o: Obj; var k: Int; init() { o = Obj(1); o = Obj(2); k = 0; o = Obj(3); print(\"body done\") } }\n"
          "do { var s = S(); s.o = Obj(4); let t = s; s.o = Obj(5); print(t.o.n, s.o.n) }\n"
          "struct T { @Hold var o: Obj = Obj(20); var k: Int; init(n: Int) { for i in 0..<n { o = Obj(i) }; k = 0 } }\n"
          "print(T(n: 2).o.n)\n"
    },
    { .name = "lifetime of what an assignment replaces", .mode = 56, .opt = true,
      .src =
          "@propertyWrapper struct Hold<T> { var wrappedValue: T; init(wrappedValue: T) { print(\"hold\"); self.wrappedValue = wrappedValue } }\n"
          "final class Obj { let n: Int; init(_ n: Int) { self.n = n; print(\"new\", n) }; deinit { print(\"gone\", n) } }\n"
          "struct S { @Hold var o: Obj; var k: Int; init() { o = Obj(1); k = 0; o = Obj(3); print(\"body done\") } }\n"
          "do { var s = S(); s.o = Obj(4); let t = s; s.o = Obj(5); print(t.o.n, s.o.n) }\n"
          "final class C { @Hold var o: Obj? = Obj(10); init(fail: Bool) throws { if fail { throw CancellationError() }; o = nil }; deinit { print(\"C gone\") } }\n"
          "do { _ = try C(fail: true) } catch { print(\"failed\") }\n"
          "_ = try C(fail: false); print(\"end\")\n"
    },
    { .name = "observers of local variables", .mode = 56,
      .src =
          LOGGED
          "func t() { @W var a: Int = 1 { willSet { print(\"will\", newValue) } didSet { print(\"did\", oldValue) } }; a = 2; a += 1; print(a) }\n"
          "t()\n"
    },
    { .name = "a wrapper with defaults in its empty initializer",
      .src =
          "@propertyWrapper struct Step { var v: Int; let by: Int; init(by: Int = 3) { print(\"Step\", by); self.by = by; v = 0 }; init(wrappedValue: Int, by: Int = 1) { print(\"Step w\", wrappedValue, by); self.by = by; v = wrappedValue }; var wrappedValue: Int { get { v } set { v = newValue / by * by } } }\n"
          "struct S { @Step var a; @Step(by: 2) var b; @Step var c = 9; @Step(by: 4) var d = 1 }\n"
          "var s = S(); s.a = 10; s.b = 5; s.c = 5; s.d = 11; print(s.a, s.b, s.c, s.d); let t = S(a: Step(by: 5), c: 1); print(t.a, t.c)\n"
          "struct T { @Step var a: Int; var b: Int; init() { a = 7; b = 1; a = 8 } }\n"
          "print(T().a)\n"
    },
    { .name = "closures that capture in an initializer",
      .src =
          LOGGED
          "class C { @W var a: Int = 1; var f: () -> Int = { 0 }; init(n: Int) { a = n; f = { [unowned self] in a += 1; return self.a }; a = f() + 10 } }\n"
          "let c = C(n: 4); print(c.a, c.f())\n"
          "struct S { @W var a: Int; init(l: [Int]) { let m = l.map { (a: Int) -> Int in a + 1 }; a = m[0]; let g = { (x: Int) in x * 2 }; a = g(a) } }\n"
          "print(S(l: [3]).a)\n"
    },
    { .name = "conditions that bind and loops that jump in an initializer", .mode = 56,
      .src =
          LOGGED
          "struct S { @W var a: Int; init(_ s: String) { if let n = Int(s), n > 0 { a = n } else if s.isEmpty { a = -1 } else { a = 0 }; a -= 1 } }\n"
          "print(S(\"5\").a, S(\"\").a, S(\"x\").a)\n"
          "struct T { @W var a: Int; let ok: Bool; init(_ l: [Int]) { var found = 0; search: for x in l { for y in l where x + y == 7 { found = x * y; break search } }\n"
          "  guard found > 0 else { ok = false; a = 0; a = -1; return }; a = found; ok = true; while a > 10 { a -= 5 } } }\n"
          "print(T([3, 4]).a, T([1]).a)\n"
    },
    { .name = "optional chaining and other instances in an initializer",
      .src =
          LOGGED
          "class C { @W var a: Int = 1; var o: C?; init(n: C?) { o = n; o?.a = 4; n?.a = 5; self.a = 6 } }\n"
          "let c = C(n: nil); print(\"=\"); let d = C(n: c); print(c.a, d.a)\n"
    },
    { .name = "an implicitly unwrapped or optional struct member",
      .src =
          LOGGED
          "struct In { @W var v: Int = 1 }\n"
          "struct S { @W var i: In? ; @W var j: In = In(v: 3); var plain = In() }\n"
          "var s = S(); s.i = In(v: 5); s.i?.v += 1; s.j.v = 9; s.plain.v = 2; print(s.i!.v, s.j.v, s.plain.v)\n"
    },
    { .name = "two types with the same member names",
      .src =
          LOGGED
          TAGGED
          "struct A1 { @W var x: Int; init(_ x: Int) { self.x = x } }\n"
          "struct A2 { @Tagged(\"k\") var x: Int = 0; init(_ x: Int) { self.x = x } }\n"
          "struct A3 { var x: Int; init(_ x: Int) { self.x = x } }\n"
          "print(A1(1).x, A2(2).x, A3(3).x)\n"
    },
    { .name = "protocol with a projected requirement", .mode = 56,
      .src =
          LOGGED
          "protocol HasProjection { var a: Int { get set }; var projected: W<Int> { get } }\n"
          "struct S: HasProjection { @W var a: Int = 1; var projected: W<Int> { $a } }\n"
          "extension HasProjection { mutating func bump() { a += projected.wrappedValue } }\n"
          "var s = S(a: 3); s.bump(); print(s.a)\n"
    },
    { .name = "two enclosing-instance classes and a plain struct",
      .src =
          OWNED
          "class A { @Owned var x: Int = 1 { didSet { print(\"x did\", oldValue, x) } }; var log: [String] = [] }\n"
          "class B: A { @Owned var y: String = \"y\"; override init() { super.init(); y = \"z\"; x = 3 } }\n"
          "let b = B(); b.x += 1; print(b.x, b.y)\n"
    },
    { .name = "swap, inout and exclusive access", .mode = 56, .opt = true,
      .src =
          "@propertyWrapper struct Raw<T> { var wrappedValue: T }\n"
          "struct S { @Raw var a: [Int]; @Raw var b: [Int]; mutating func turn() { b = a; a.append(3); a.withUnsafeMutableBufferPointer { $0[0] = 42 } } }\n"
          "var s = S(a: [1], b: [2]); s.turn(); print(s.a, s.b)\n"
    },
};

int main(int argc, char **argv) {
    return ds_run_cases("wrapper", k_cases, DS_COUNT(k_cases), ds_property_wrappers, argc, argv);
}

// ---- upClass
func upClass() -> String { let c = Cat("x"); let a: Animal = c; let m: Animal? = c; let n: Animal?? = c; return text(a.call(), m!.call(), n!!.call()) }
// ---- upArray
func upArray() -> String { let cats = [Cat("a"), Lion("b")]; let all: [Animal] = cats; let maybe: [Animal?] = cats; let any: [Any] = cats.map(\.name); return text(all.map { $0.call() }, maybe.count, any) }
// ---- upDictionary
func upDictionary() -> String { let d: [String: Cat] = ["k": Lion("z")]; let e: [String: Animal] = d; let f: [String: Any] = ["a": 1, "b": "two", "c": [1, 2]]; return text(e["k"]!.call(), f["b"]!, f.count) }
// ---- upSet
func upSet() -> String { let s: Set<Bell> = [Bell(), Bell(volume: 5)]; let t = Set<AnyHashable>(s.map { AnyHashable($0) }); let u: Set<AnyHashable> = [1, "a", 2.5]; return text(t.count, u.contains("a"), u.contains(2)) }
// ---- toExistential
func toExistential() -> String { let q: any Quiet = Bell(); let l: any Loud = q; let m: (any Loud)? = Horn.big(4); return text(volumeOf(l), volumeOf(Horn.small), m?.volume ?? 0, volumeOf(Lion("i")), q.hush) }
// ---- openExistential
func openExistential() -> String { let l: any Loud = Horn.big(6); let q: any Quiet = Bell(); return text(genericVolume(l), genericVolume(q), l.twice()) }
// ---- existentialArray
func existentialArray() -> String { let all: [any Loud] = [Bell(), Horn.small, Lion("j")]; let quiet: [any Quiet] = [Bell(volume: 8)]; let more: [any Loud] = quiet + all; return text(all.map(\.volume), more.map { $0.volume }) }
// ---- toAny
func toAny() -> String { let a: Any = 1; let b: Any? = "s"; let c: Any = Optional(3) as Any; let d: [Any?] = [nil, 1]; return text(a, b ?? "-", c, d.count) }
// ---- tupleParts
func tupleParts() -> String { let t: (Animal, any Loud) = (Cat("t"), Bell()); let u: (a: Int, b: Double) = (1, 2); let v: (Int?, Any) = (3, "q"); return text(t.0.call(), t.1.volume, u.a, u.b, v.0 ?? 0, v.1) }
// ---- functionUp
func functionUp() -> String { let f: (Animal) -> Cat = { Cat($0.name + "!") }; let g: (Cat) -> Animal = f; let h: (Lion) -> Any = f; return text(g(Cat("o")).call(), apply(f, Lion("p")), (h(Lion("q")) as! Cat).name) }
// ---- functionOptional
func functionOptional() -> String { let f: (Int) -> Int = { $0 * 2 }; let g: (Int) -> Int? = f; let h: ((Int) -> Int)? = f; let k: (Int) throws -> Int = f; return text(g(2)!, h?(3) ?? 0, (try? k(4)) ?? 0) }
// ---- functionAny
func functionAny() -> String { let f: () -> Any = { 5 }; let g: (Any) -> String = { "\($0)" }; let h: (Int) -> String = g; return text(f(), h(6), [1, 2].map(g)) }
// ---- metaUp
func metaUp() -> String { let t: Animal.Type = Lion.self; let u: Any.Type = t; let o: AnyObject.Type = Cat.self; let l: any Loud.Type = Lion.self; return text(kindOf(Cat.self), t.kind, u, o, l, kindOf(t)) }
// ---- metaArray
func metaArray() -> String { let all: [Animal.Type] = [Animal.self, Cat.self, Lion.self]; let d: [String: Any.Type] = ["i": Int.self, "b": Bell.self]; return text(all.map { $0.kind }, d["i"]!, all[1] == Cat.self) }
// ---- metaCast
func metaCast() -> String { let t: Any.Type = Lion.self; return text(t is Animal.Type, (t as? Cat.Type)?.kind ?? "-", (t as? any Loud.Type) != nil, (Int.self as Any.Type) is Animal.Type) }
// ---- metaOf
func metaOf() -> String { let a: Animal = Lion("m"); let l: any Loud = Bell(); return text(type(of: a).kind, type(of: l), type(of: a) == Lion.self, type(of: 3)) }
// ---- pointerFromArray
func pointerFromArray() -> String { var a = [0, 0, 0]; fill(&a, 3); return text(a, sum(a, 3), sum([4, 5], 2)) }
// ---- pointerFromVar
func pointerFromVar() -> String { var n = 3; fill(&n, 1); n += 4; return text(n, sum(&n, 1), bytes("four")) }
// ---- pointerClosure
func pointerClosure() -> String { var n = 3; let r = withUnsafeMutablePointer(to: &n) { p -> Int in p.pointee += 2; return p.pointee }; return text(n, r, withUnsafePointer(to: n) { $0.pointee }) }
// ---- implicitForce
func implicitForce() -> String { let n: Int! = 4; let s: String! = "s"; let k: Int = n; return text(n + 1, k, s.count, [n!, 2], s + "t", n == 4) }
// ---- cgDouble
func cgDouble() -> String { let d = 1.5; let c: CGFloat = 2; let e: Double = c; let f: CGFloat = d * 2; let s = CGSize(width: d, height: 3); return text(e, f, c * d, s.width + d, min(c, d)) }
// ---- anyHashable
func anyHashable() -> String { var d: [AnyHashable: Any] = ["a": 1, 2: "b"]; d[Bell()] = 3; let h: AnyHashable = "a"; return text(d.count, d[h] as? Int ?? 0, d[2] as? String ?? "-", h == AnyHashable("a")) }
// ---- bridge
func bridge() -> String { let s: NSString = "abc" as NSString; let a = [1, 2] as NSArray; let n = 3 as NSNumber; let t = s as String; return text(s.length, a.count, n.intValue, t + "d", (a as? [Int]) ?? []) }
// ---- errorUp
struct Bad: Error { var code = 4 }
func errorUp() -> String { let e: any Error = Bad(); let r: Result<Int, any Error> = .failure(Bad(code: 5)); do { throw e } catch let b as Bad { if case .failure(let x) = r { return text(b.code, (x as? Bad)?.code ?? 0) }; return "-" } catch { return "?" } }
// ---- ternaryUp
func ternaryUp(_ c: Bool = true) -> String { let a: Animal = c ? Cat("a") : Lion("b"); let l: any Loud = c ? Bell() : Horn.small; let n: Int? = c ? 3 : nil; let x: Double = c ? 1 : 2.5; return text(a.call(), l.volume, n ?? 0, x) }
// ---- coalesceUp
func coalesceUp(_ m: Lion? = nil, _ n: Int? = nil) -> String { let a: Animal = m ?? Cat("d"); let l: any Loud = m ?? Lion("e"); let o: Int? = n ?? nil; let d: Double = n.map(Double.init) ?? 1; return text(a.call(), l.volume, o == nil, d) }
// ---- returnUp
func madeLoud(_ n: Int) -> any Loud { if n == 0 { return Bell() }; return Horn.big(n) }
func madeMaybe(_ n: Int) -> Animal? { n == 0 ? nil : Cat("r") }
func returnUp() -> String { text(madeLoud(0).volume, madeLoud(9).volume, madeMaybe(1)!.call(), madeMaybe(0) == nil) }
// ---- variadicUp
func names(_ a: Animal?...) -> [String] { a.map { $0?.name ?? "-" } }
func variadicUp() -> String { text(names(Cat("v"), nil, Lion("w")), names()) }
// ---- setPath
func setPath() -> String { var o = Outer(); o.inner.n = 5; o.inner.tags.append("t"); o.inner.tags[0] += "u"; o.inner.maybe = 3; o.inner.maybe! += 1; o.inner.maybe? *= 2; return text(o.inner.n, o.inner.tags, o.inner.maybe!) }
// ---- setComputed
func setComputed() -> String { var o = Outer(); o.total = 9; o.total += 1; o.watched = 4; o.watched -= 1; addOne(&o.total); addOne(&o.watched); return text(o.total, o.writes, o.inner.n) }
// ---- setSubscript
func setSubscript() -> String { var o = Outer(); o[0] = 6; o[1] += 2; addOne(&o[0]); o.list[1].bump(); o.list[0].tags += ["x"]; return text(o[0], o[1], o.writes, o.list[0].tags) }
// ---- setTable
func setTable() -> String { var o = Outer(); o.table["a"] = Inner(n: 2); o.table["a"]?.n += 3; o.table["b", default: Inner()].bump(); o[name: "c"] = .init(n: 8); o[name: "c"]?.bump(); o.table["a"]?.maybe = 1; return text(o.table["a"]!.n, o.table["b"]!.n, o[name: "c"]!.n, o.table["a"]!.maybe!) }
// ---- setOptional
func setOptional() -> String { var o = Outer(); o.other?.n = 4; let first = o.other == nil ? "none" : "some"; o.other = Inner(); o.other?.n = 4; o.other!.bump(); o.other?.tags.append("k"); return text(first, o.other!.n, o.other?.tags ?? []) }
// ---- setClass
func setClass() -> String { let h = Holder(1); h.outer.inner.n = 3; h.outer[0] = 5; h.next = Holder(2); h.next?.outer.total = 6; h.next?.back = h; h.next!.back!.outer.watched = 2; addOne(&h.outer.inner.n); return text(h.outer.inner.n, h.outer[0], h.next!.outer.total, h.outer.watched, h.next?.back?.id ?? 0) }
// ---- setLocalType
nonisolated(unsafe) var counter = 0
func setLocalType() -> String { counter = 4; counter += 1; addOne(&counter); var c = counter; let f = { c += counter; return c }; return text(f(), f(), c) }
// ---- setSelf
func setSelf() -> String { var o = Outer(); o.reset(); var l = Light.red; l.toggle(); let one = l; l.toggle(); return text(o.inner.n, one, l) }
// ---- setTuple
func setTuple() -> String { var a = 1, b = 2; var t = (x: 1, y: (2, "s")); (a, b) = (b, a); t.y.0 += 5; t.y.1 = "z"; (_, t.x) = (0, 9); let (p, (q, _)) = t; var arr = [1, 2]; (arr[0], arr[1]) = (arr[1], arr[0]); return text(a, b, t.x, p, q, arr) }
// ---- setGrid
func setGrid() -> String { var g = Grid(cells: [[1, 2], [3, 4]]); g[0, 1] = 9; g[1, 0] += 5; addOne(&g[1, 1]); g.cells.swapAt(0, 1); return text(g.cells) }
// ---- setWrapped
func setWrapped() -> String { var k = Knob(); k.level = 30; let a = k.level; k.level -= 7; addOne(&k.level); k.$level = Clamped(wrappedValue: 2); k.label += "!"; return text(a, k.level, k.label, k.$level.wrappedValue) }
// ---- setKeyPath
func setKeyPath() -> String { var o = Outer(); let p = \Outer.inner.n; o[keyPath: p] = 8; o[keyPath: p] += 1; let h = Holder(3); h[keyPath: \.outer.watched] = 5; return text(o.inner.n, h.outer.watched) }
// ---- setInClosure
func setInClosure() -> String { var o = Outer(), log: [String] = []; let f = { (n: Int) in o.inner.n = n; log.append("\(n)") }; f(3); f(4); [1, 2].forEach { o.list[0].n += $0 }; return text(o.inner.n, log, o.list[0].n) }
// ---- inoutClosure
func change(_ o: inout Outer, _ f: (inout Inner) -> Void) { f(&o.inner) }
func inoutClosure() -> String { var o = Outer(); change(&o) { $0.n = 6; $0.tags = ["q"]; $0.bump() }; let c = [1, 2, 3].reduce(into: [Int: Int]()) { $0[$1 % 2, default: 0] += $1 }; return text(o.inner.n, o.inner.tags, c[1]!, c[0]!) }
// ---- discard
func discard() -> String { _ = Cat("d").call(); _ = (1, 2); let _ = Bell(); var n = 0; _ = { n = 3 }(); return text(n) }
// ---- castDown
func castDown() -> String { let all: [Animal] = [Cat("a"), Lion("b"), Animal("c")]; return text(all.compactMap { $0 as? Lion }.count, all.filter { $0 is Cat }.count, (all as? [Cat]) == nil, (all[1] as! Lion).volume, (all[1] as? any Loud)?.volume ?? 0) }
// ---- castAny
func castAny() -> String { let v: [Any] = [1, "a", 2.5, Bell(), [1, 2], ["k": 1], Optional<Int>.none as Any]; return v.map { switch $0 { case let n as Int: "i\(n)"; case let s as String: "s\(s)"; case is Double: "d"; case let l as any Loud: "l\(l.volume)"; case let a as [Int]: "a\(a.count)"; case let d as [String: Int]: "m\(d.count)"; default: "-" } }.joined(separator: ",") }
// ---- optionalMap
func optionalMap(_ n: Int? = 4) -> String { let a: Any? = n; let d = n.map { Double($0) }; let o = n.flatMap { $0 > 3 ? "\($0)" : nil }; let b: Bool? = n.map { $0 > 1 }; return text(a!, d!, o!, b == true) }
// ---- genericUp
struct Wrap<T> { var v: T; func get<U>(_ f: (T) -> U) -> Wrap<U> { Wrap<U>(v: f(v)) } }
func genericUp() -> String { let w: Wrap<any Loud> = Wrap(v: Bell()); let x: Wrap<Animal> = .init(v: Cat("g")); let y = Wrap(v: 2).get { $0 + 1 }; let z: Wrap<Int?> = Wrap(v: 3); return text(w.v.volume, x.v.call(), y.v, z.v ?? 0) }

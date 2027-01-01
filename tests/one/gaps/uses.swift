// One item after each line with a name; each goes into a file of its own. Compiled by both.
// ---- optionalSome
func optionalSome(_ n: Int) -> Int? { Optional.some(n) }
// ---- optionalModule
func optionalModule(_ n: Int) -> Int? { Swift.Optional.some(n) }
// ---- optionalLet
func optionalLet(_ n: Int) -> Int? { let x = Optional.some(n); return x }
// ---- optionalNone
func optionalNone(_ n: Int) -> Int? { n > 1 ? Optional.none : Optional.some(n) }
// ---- optionalTwice
func optionalTwice(_ s: String) -> String?? { Optional.some(Optional.some(s)) }
// ---- optionalGeneric
func optionalGeneric<T>(_ t: T) -> T? { let x = Optional.some(t); return x }
// ---- resultSuccess
func resultSuccess(_ n: Int) -> Result<Int, any Error> { Result.success(n) }
// ---- boxSome
func boxSome(_ n: Int) -> Box<Int> { Box.some(n) }
// ---- boxPair
func boxPair<T>(_ t: T) -> Box<T> { let b = Box.pair(t, 3); return b }
// ---- boxNone
func boxNone() -> Box<String> { Box.none }
// ---- boxEmpty
func boxEmpty() -> Box<String> { Box.empty }
// ---- boxMake
func boxMake(_ s: String) -> Box<String> { let b = Box.make(s); return b }
// ---- boxInit
func boxInit(_ n: Int) -> Box<Int> { Box.init(both: n) }
// ---- boxPlainInit
func boxPlainInit(_ n: Int8) -> Box<Int8> { let b = Box(both: n); return b }
// ---- boxNested
func boxNested(_ n: Int) -> Box<Int>.Kind { Box.Kind.a(n) }
// ---- boxNestedPlain
func boxNestedPlain() -> Box<Int>.Kind { Box.Kind.z }
// ---- boxKind
func boxKind(_ s: String) -> Box<String>.Kind { let k = Box.kind(s); return k }
// ---- boxFunction
func boxFunction(_ n: [Int8]) -> [Box<Int8>] { let f: (Int8) -> Box<Int8> = Box.make; return [f(n[0]), f(n[1])] }
// ---- boxCaseFunction
func boxCaseFunction(_ n: Int8) -> Box<Int8> { let f: (Int8) -> Box<Int8> = Box.some; return f(n) }
// ---- packOf
func packOf(_ s: String, _ d: Double) -> Pack<String, Double> { Pack.of(s, d) }
// ---- packTwice
func packTwice(_ s: String) -> Pack<String, String> { Pack.twice(s) }
// ---- refMade
func refMade(_ s: String) -> String { let r = Ref.made(s); r.t += "!"; return r.t }
// ---- madeInit
func madeInit(_ n: Int) -> Int { let m = Made { n + 1 }; return m.c }
// ---- literalMember
func literalMember() -> Double? { Optional.some(3) }
// ---- castSwitch
func castSwitch(_ a: Any) -> String {
    switch a {
    case let n as Int: return "int \(n)"
    case let s as String: return "string " + s
    case let d as Dog: return d.name()
    case is Animal: return "some animal"
    default: return "none"
    }
}
// ---- castWhere
func castWhere(_ a: Any) -> Int {
    switch a {
    case let n as Int where n > 5: return n
    case 3 as Int: return 33
    case let (x, y) as (Int, Int): return x * 10 + y
    case var n as Int: n += 1; return -n
    default: return 9
    }
}
// ---- castIf
func castIf(_ a: Any) -> String { if case let s as String = a { return s }; return "no" }
// ---- castGuard
func castGuard(_ a: Any) -> Int { guard case let n as Int = a else { return -1 }; return n }
// ---- castTuple
func castTuple(_ a: Any, _ y: Int) -> Int { if case let (x as Int, z) = (a, y) { return x + z }; return y }
// ---- castTupleSwitch
func castTupleSwitch(_ a: Any, _ b: Any) -> String {
    switch (a, b) {
    case let (x as Int, y as Int): return "\(x) \(y)"
    case (let x as String, _): return x
    case (_, let y as String): return y
    default: return "none"
    }
}
// ---- castFor
func castFor(_ list: [Any]) -> Int { var sum = 0; for case let n as Int in list { sum += n }; return sum }
// ---- castCatch
func castCatch(_ n: Int) -> String {
    do { return "\(try fail(n))" } catch let e as E {
        if case .one(let k) = e { return "one \(k)" }
        return "two"
    } catch let o as Other { return o.s } catch { return "else" }
}
// ---- castClass
func castClass(_ a: Animal) -> String {
    switch a {
    case let p as Pup: return "P" + p.name()
    case let d as Dog: return "D" + d.name()
    default: return a.name()
    }
}
// ---- castExistential
func castExistential(_ a: Any) -> Int { if case let p as any P = a { return p.p }; return -1 }
// ---- castGeneric
func castGeneric<T>(_ a: Any, _ t: T) -> T { if case let x as T = a { return x }; return t }
// ---- castOptional
func castOptional(_ a: Any?) -> Int { if case let n as Int = a { return n }; return -1 }
// ---- castSome
func castSome(_ a: Any?) -> Int { if case let (n as Int)? = a { return n }; return -1 }
// ---- castPayload
func castPayload(_ b: Box<Any>) -> Int {
    switch b {
    case .some(let n as Int): return n
    case let .pair(s as String, n): return s.count + n
    default: return -1
    }
}
// ---- chooseInt
func chooseInt(_ n: Int) -> Int { let x = n > 1 ? 7 : 8; return x }
// ---- chooseDouble
func chooseDouble(_ n: Int) -> Double { let x = n > 1 ? 1.5 : -2.5; return x }
// ---- chooseMixed
func chooseMixed(_ n: Int) -> Double { let x = n > 1 ? 1 : 2.5; return x }
// ---- chooseString
func chooseString(_ n: Int) -> String { let x = n > 1 ? "a" : "b"; return x }
// ---- chooseNil
func chooseNil(_ n: Int) -> Int? { let x = n > 1 ? 1 : nil; return x }
// ---- chooseNilFirst
func chooseNilFirst(_ n: Int) -> Double? { let x = n > 1 ? nil : 2.5; return x }
// ---- chooseNested
func chooseNested(_ n: Int) -> Int { let x = n > 1 ? (n > 2 ? 1 : 2) : n < 0 ? 3 : 4; return x }
// ---- chooseNestedMixed
func chooseNestedMixed(_ n: Int) -> Double? { let x = n > 1 ? (n > 2 ? 1 : 2.5) : nil; return x }
// ---- chooseOptional
func chooseOptional(_ n: Int, _ o: Int?) -> Int? { let x = n > 1 ? n : o; return x }
// ---- chooseOptionalWanted
func chooseOptionalWanted(_ n: Int) -> Int? { let x: Int? = n > 1 ? n : 2; return x }
// ---- chooseOptionalTwice
func chooseOptionalTwice(_ n: Int, _ o: Int?) -> Int?? { let x: Int?? = n > 1 ? o : 3; return x }
// ---- chooseClass
func chooseClass(_ n: Int) -> String { let x = n > 1 ? Dog() : Cat(); return x.name() }
// ---- chooseClassOptional
func chooseClassOptional(_ n: Int, _ d: Dog?) -> String { let x = n > 1 ? d : Cat(); return x?.name() ?? "nil" }
// ---- chooseSubclass
func chooseSubclass(_ n: Int) -> String { let x = n > 1 ? Pup() : Dog(); return x.name() }
// ---- chooseAny
func chooseAny(_ n: Int) -> Any { let x: Any = n > 1 ? 1 : 2.5; return x }
// ---- chooseAnyText
func chooseAnyText(_ n: Int, _ s: String) -> Any { let x: Any = n > 1 ? n : s; return x }
// ---- chooseAnyNested
func chooseAnyNested(_ n: Int) -> Any { let x: Any = n > 1 ? (n > 2 ? 1 : 2.5) : "a"; return x }
// ---- chooseAnyOptional
func chooseAnyOptional(_ n: Int, _ o: Int?) -> Any? { let x: Any? = n > 1 ? n : o; return x }
// ---- chooseExistential
func chooseExistential(_ n: Int, _ s: String) -> Int { let x: any P = n > 1 ? n : s; return x.p }
// ---- chooseCharacter
func chooseCharacter(_ n: Int) -> Character { let x = n > 1 ? "a" : "b" as Character; return x }
// ---- chooseSmall
func chooseSmall(_ n: Int) -> UInt8 { let x = n > 1 ? 1 as UInt8 : 2; return x }
// ---- chooseArray
func chooseArray(_ n: Int) -> [Int] { let x = n > 1 ? [1] : []; return x }
// ---- chooseTuple
func chooseTuple(_ n: Int) -> (Int, String) { let x = n > 1 ? (1, "a") : (2, "b"); return x }
// ---- chooseVar
func chooseVar(_ n: Int) -> Int { var x = n > 1 ? 7 : 8; x += n; _ = n > 1 ? 1 : 2; return x }
// ---- chooseOperand
func chooseOperand(_ n: Int) -> Double { let x = (n > 1 ? 1 : 2) + 2.5; return x }
// ---- chooseMember
func chooseMember(_ n: Int) -> Int { let x = (n > 1 ? "abc" : "b").count; return x }
// ---- textTry
func textTry(_ n: Int) -> String { let s = "\(try? fail(n))"; return s }
// ---- textTryValue
func textTryValue(_ n: Int) -> String { "a \((try? fail(n)) ?? -1) b" }
// ---- textMap
func textMap(_ x: Int?) -> String { "\(x.map { $0 + 1 })" }
// ---- textMapArray
func textMapArray(_ x: [Int]) -> String { "\(x.map { $0 * 2 })" }
// ---- textChoose
func textChoose(_ n: Int) -> String { "\(n > 1 ? 1 : 2) \(n > 1 ? "x" : "y")" }
// ---- textChooseMixed
func textChooseMixed(_ n: Int) -> String { "\(n > 1 ? 1 : 2.5)" }
// ---- textSome
func textSome(_ n: Int) -> String { "\(Optional.some(n))" }
// ---- chooseBoxed
func chooseBoxed(_ n: Int, _ o: Int?) -> [Any] { let x: Any = n > 1 ? n : o as Any; let y: Any = n > 1 ? "t" : n; return [x, y] }
// ---- chooseTupleMixed
func chooseTupleMixed(_ n: Int) -> (Double, Int) { let x = n > 1 ? (1, 2) : (2.5, 3); return x }
// ---- chooseTupleWanted
func chooseTupleWanted(_ n: Int) -> (Int?, String) { let x: (Int?, String) = n > 1 ? (1, "a") : (nil, "b"); return x }
// ---- chooseResult
func chooseResult(_ n: Int) -> Int? { n > 1 ? n : nil }
// ---- chooseArgument
func chooseArgument(_ n: Int) -> Int { let b = Made { n > 1 ? 7 : 8 }; return b.c }
// ---- chooseDefault
func chooseDefault(_ n: Int, _ d: Double = 1 > 2 ? 1 : 2.5) -> Double { d }
// ---- chooseClosure
func chooseClosure(_ n: Int) -> Int { let f = { (k: Int) in k > 1 ? 7 : 8 }; return f(n) }
// ---- chooseFunctions
func chooseFunctions(_ n: Int) -> Int { let f = n > 1 ? { (k: Int) in k + 1 } : { $0 * 2 }; return f(n) }
// ---- chooseBoxedOptional
func chooseBoxedOptional(_ n: Int, _ o: Int?) -> Any { let x: Any = n > 1 ? n : o; return x }
// ---- chooseOptionalBoxed
func chooseOptionalBoxed(_ n: Int, _ o: Int?) -> Any { let x: Any = n > 1 ? o : n; return x }
// ---- chooseLiteralBoxed
func chooseLiteralBoxed(_ n: Int, _ o: Int?) -> Any { let x: Any = n > 1 ? 1 : o; return x }
// ---- castSwitchPlain
func castSwitchPlain(_ a: Any) -> String {
    switch a {
    case let s as String: return s
    case let (x as Int, y) as (Any, Int): return x > y ? "more" : "less"
    case is Int: return "int"
    case let d as Dog: return d.name()
    case is Animal: return "some animal"
    default: return "none"
    }
}
// ---- castTupleParts
func castTupleParts(_ a: Any, _ b: Any) -> Int {
    switch (a, b) {
    case let (x as Int, y as Int): return x - y
    case (let x as Int, _): return x
    case (_, let y as Int): return -y
    default: return 0
    }
}
// ---- castCatchPlain
func castCatchPlain(_ body: () throws -> Int) -> Int { do { return try body() } catch let e as E { _ = e; return -1 } catch { return -2 } }
// ---- castVar
func castVar(_ a: Any) -> Int { if case var n as Int = a { n += 1; return n }; return 0 }
// ---- castSame
func castSame(_ n: Int, _ o: Int?) -> Int { if case let (x as Int, y?) = (n, o) { return x + y }; return -1 }
// ---- castSuper
func castSuper(_ d: Dog) -> String { if case let a as Animal = d { return a.name() }; return "no" }
// ---- wantedClass
func wantedClass(_ n: Int) -> String { let x: Animal = n > 1 ? Dog() : Cat(); let y: Animal? = n > 1 ? Pup() : nil; return x.name() + (y?.name() ?? "nil") }
// ---- wantedOptional
func wantedOptional(_ n: Int, _ o: Int?) -> [Int?] { let x: Int? = n > 1 ? 5 : o; let y: Int?? = n > 1 ? n : o; return [x, y ?? -1] }
// ---- wantedDouble
func wantedDouble(_ n: Int, _ d: Double) -> Double? { let x: Double? = n > 1 ? 1 : nil; let y: Double = n > 1 ? 1 : d; return n > 2 ? x : y }
// ---- wantedArray
func wantedArray(_ n: Int) -> [Any] { let x: [Any] = n > 1 ? [1] : ["a", 2.5]; return x }
// ---- wantedArrayOfOptional
func wantedArrayOfOptional(_ n: Int, _ a: [Int]) -> [Int?] { let x: [Int?] = n > 1 ? a : [nil, 1]; return x }
// ---- wantedCGFloat
func wantedCGFloat(_ n: Int, _ d: Double) -> CGFloat { let x: CGFloat = n > 1 ? d : 1; return x }
// ---- wantedTupleOfValue
func wantedTupleOfValue(_ n: Int, _ t: (Int, Int)) -> (Int?, Int) { let x: (Int?, Int) = n > 1 ? t : (1, 2); return x }
// ---- wantedGeneric
func wantedGeneric<T>(_ n: Int, _ t: T, _ o: T?) -> T? { let x = n > 1 ? t : o; return x }
// ---- wantedMetatype
func wantedMetatype(_ n: Int) -> String { let x = n > 1 ? Dog.self : Cat.self; return "\(x)" }
// ---- wantedMember
func wantedMember(_ n: Int) -> Box<Int> { let x: Box<Int> = n > 1 ? .some(n) : Box.none; let y = n > 2 ? Box.some(n) : .none; return n > 3 ? x : y }
// ---- wantedReturn
func wantedReturn(_ n: Int, _ o: Int?) -> Any? { n > 1 ? n : o }
// ---- wantedArgument
func wantedArgument(_ n: Int, _ o: Int?) -> String { func take(_ a: Any) -> String { a is Int ? "some" : "none" }; return take(n > 1 ? 1 : 2.5) + take(n > 1 ? "a" : n) }
// ---- wantedAssigned
func wantedAssigned(_ n: Int, _ o: Int?) -> Any { var x: Any = 0; x = n > 1 ? o : n; return x }
// ---- besideChain
func besideChain(_ s: Sized?) -> [String] { [said(s?.h ?? 0), said(s?.n ?? 0), said(s?.next?.y ?? 0), said(s?.next?.w ?? 1), said(s?.next?.z.count ?? 0), said(s?.h ?? -3)] }
// ---- besideCall
func besideCall(_ s: Sized?, _ e: Held<Bool>) -> [String] { [said(s?.m() ?? 0), said(s?.area() ?? 0), said(s?[1] ?? 0), said(s?.same(1.5) ?? 0), said(e.value ?? true)] }
// ---- besideOpen
func besideOpen(_ e: Held<Bool>) -> [String] { [said(e.mapped { $0 ? 1.5 : -1.5 }.value ?? 0)] }
// ---- besideGeneric
func besideGeneric(_ s: Sized, _ d: Double) -> [String] { [said(s.same(d) ?? 0), said(s.none(d) ?? 0), said(s.none(1.5) ?? 0), said(s.noneMade { d } ?? 0)] }
// ---- besideKnown
func besideKnown<Q: Keeps>(_ q: Q, _ s: Sized, _ d: Double) -> [String] where Q.Item == Double { [said(q.fixed() ?? 0), said(q.item(1) ?? -1), said(q.whole(2)?.n ?? -1.5), said(s.half(d) ?? 0), said(Sized(no: 1)?.n ?? 0.5), said(Double("x") ?? 0)] }
// ---- besideRival
func besideRival(_ a: [Double]) -> [String] { [said(a.dropFirst().first ?? 0)] }
// ---- besideRivalOwn
func besideRivalOwn(_ s: Sized) -> [String] { [said(s.two() ?? 0)] }
// ---- besideRivalGlobal
func besideRivalGlobal() -> [String] { [said(twoGlobal() ?? 0)] }
// ---- besideDefault
func besideDefault(_ s: Lister<Rated>) -> [String] { [said(s.find(1)?.rating ?? -1), said(s.find(1)?.plain ?? -1)] }
// ---- besideDefaultOwn
func besideDefaultOwn(_ s: Lister<Rated>) -> [String] { [said(s.own(1)?.rating ?? -1), said(s.spare(1)?.rating ?? -1), said(s.own(1)?.plain ?? -1)] }
// ---- besideDefaultAny
func besideDefaultAny(_ s: any Finds<Rated>) -> [String] { [said(s.find(1)?.rating ?? -1), said(s.own(1)?.rating ?? -1), said(s.find(1)?.plain ?? -1)] }
// ---- besideDefaultWhole
func besideDefaultWhole(_ s: Lister<Double>) -> [String] { [said(s.find(1) ?? -1), said(s.own(1) ?? -1), said(s.spare(1) ?? -1)] }
// ---- besideCast
func besideCast(_ box: Any) -> [String] { [said(box as? Int ?? -5), said(box as? Double ?? 7), said((box as? Sized)?.h ?? 0)] }
// ---- besideArray
func besideArray(_ d: [String: Double], _ a: [Double]) -> [String] { [said(d["a"] ?? 0), said(a.first ?? 0), said(a.max() ?? 0), said(a.map { $0 }.first ?? 0), said(Double("3") ?? 0)] }
// ---- besideText
func besideText(_ s: Sized?, _ box: Any) -> [String] { [said(s?.h ?? box), said(s?.h ?? "none"), said(s?.h ?? s?.next?.w ?? 0)] }
// ---- besideTry
func besideTry(_ yes: Bool) -> [String] { [said((try? sized(yes))?.h ?? 0)] }
// ---- stringLiterals
func stringLiterals() -> [String] { [1, 2].map { "\($0)" } + [1, 2].map { k in return "<\(k)>" } }
// ---- stringLast
func stringLast() -> [String] { [1, 2].map { pathed("\($0)", $0) } + [1, 2.5].map { "\($0)" } }
// ---- stringNested
func stringNested() -> [String] { ["a", "b"].map { x in "\(x)\([1].map { "\($0)\(x)" })" } }
// ---- stringStatements
func stringStatements() -> [String] { [1, 2].map { (k) -> String in let t = "\(k)"; let k = "z"; return t + k } }
// ---- pathAsked
func pathAsked(_ a: [String], _ s: [Sized]) -> [String] { [counted(a, id: \.self), counted(s, id: \.h), counted(s, id: \.n), ranked(\.h)] }
// ---- pathOptional
func pathOptional() -> [String] { let a: KeyPath<Sized, Double>? = \.h; let b: PartialKeyPath<Sized> = \.h; let c: AnyKeyPath = \Sized.h; let d: [KeyPath<Sized, Double>] = [\.h]; return [a == b ? "same" : "other", b == c ? "same" : "other", "\(type(of: d[0]))"] }
// ---- catchCase
func catchCase(_ e: any Error) -> String {
    do { throw e } catch Missing.at(4) { return "four" } catch Missing.at(let n) where n > 9 { return "large \(n)" }
    catch Missing.at(let n) { return "at \(n)" } catch let Missing.named(name, code) { return name + "\(code)" }
    catch Missing.closed { return "closed" } catch Generic<Int>.one(let n) { return "one \(n)" } catch let d as Missing.Deep { return "deep \(d.n)" } catch { return "other" }
}
// ---- matchCase
func matchCase(_ e: any Error, _ m: Missing?) -> String {
    var all = ""
    if case Missing.at(let n) = e { all += "at \(n)" }
    if case Missing.at(let n)? = m { all += " in \(n)" }
    switch m { case Missing.closed?: all += " closed"; case .none: all += " none"; default: all += " some" }
    return all
}
// ---- builderOverload
struct TakesInts: HasInts { func f(_ n: Int) -> [Int] { n; 2 }; func f(_ s: String) -> [Int] { [s.count] }; subscript(i: Int) -> [Int] { i; 7 } }
func builderOverload() -> [[Int]] { let t = TakesInts(); return [t.f(1), t.f("abc"), t[5]] }

/* Standalone Swift source cases, each parsed in a fresh context. */
#include "../compiler/parser.h"
#include "../compiler/typecheck.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;
    const char *source;
    bool valid;
    const char *global;
    const char *type;
} Case;

#define VALID(name, source) {name, source, true, NULL, NULL}
#define INVALID(name, source) {name, source, false, NULL, NULL}
#define TYPED(name, source, global, type) {name, source, true, global, type}

/* Initialization tests. */
static const Case init_cases[] = {
    VALID("one assignment",
          "func f() -> Int { let x: Int; x = 2; return x }"),
    VALID("mutable reassignment",
          "func f() -> Int { var x: Int; x = 1; x = 2; return x }"),
    INVALID("read before assignment",
          "func f() -> Int { let x: Int; return x }"),
    INVALID("mutable read",
          "func f() -> Int { var x: Int; return x }"),
    INVALID("self read",
          "func f() -> Int { let x: Int; x = x + 1; return x }"),
    INVALID("double assignment",
          "func f() -> Int { let x: Int; x = 1; x = 2; return x }"),
    INVALID("initialized constant",
          "func f() -> Int { let x = 1; x = 2; return x }"),
    INVALID("immutable parameter",
          "func f(_ x: Int) -> Int { x = 1; return x }"),
    INVALID("invalid assigned type",
          "func f() -> Int { let x: Int; x = \"bad\"; return x }"),
    INVALID("compound before initialization",
          "func f() -> Int { var x: Int; x += 2; return x }"),
    INVALID("compound on immutable",
          "func f() -> Int { let x: Int; x = 1; x += 2; return x }"),
    VALID("compound after initialization",
          "func f() -> Int { var x: Int; x = 1; x += 2; return x }"),
    VALID("two arms",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 1 } else { x = 2 }; return x }"),
    INVALID("missing else",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 1 }; return x }"),
    INVALID("conditional reinitialization",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 1 }; x = 3; return x }"),
    INVALID("assignment after merge",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 1 } else { x = 2 }; x = 3; return x }"),
    INVALID("duplicate in one arm",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 1; x = 4 } else { x = 2 }; return x }"),
    INVALID("wrong branch read",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 1 } else { return x }; return x }"),
    VALID("early then return",
          "func f(_ c: Bool) -> Int { let x: Int; if c { return -1 } else { x = 2 }; return x }"),
    VALID("early else return",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 1 } else { return 3 }; return x }"),
    VALID("discard exiting assignment",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 1; return x }; x = 2; return x }"),
    VALID("throwing path exits",
          "enum E: Error { case bad }; func f(_ c: Bool) throws -> Int { let x: Int; if c { throw E.bad } else { x = 2 }; return x }"),
    VALID("never exits",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 2 } else { fatalError(\"stop\") }; return x }"),
    VALID("else if chain",
          "func f(_ c: Bool, _ d: Bool) -> Int { let x: Int; if c { x = 1 } else if d { x = 2 } else { x = 3 }; return x }"),
    INVALID("missing chain path",
          "func f(_ c: Bool, _ d: Bool) -> Int { let x: Int; if c { x = 1 } else if d { x = 2 }; return x }"),
    VALID("nested join",
          "func f(_ c: Bool, _ d: Bool) -> Int { let x: Int; if c { if d { x = 0 } else { return 1 } } else { x = 3 }; return x }"),
    VALID("mutable repair",
          "func f(_ c: Bool) -> Int { var x: Int; if c { x = 1 }; x = 3; return x }"),
    INVALID("mutable partial join",
          "func f(_ c: Bool) -> Int { var x: Int; if c { x = 1 }; return x }"),
    VALID("two delayed bindings",
          "func f(_ c: Bool) -> Int { let x: Int; let y: Int; if c { x = 3; y = x } else { y = 4; x = y }; return x + y }"),
    INVALID("independent bindings",
          "func f(_ c: Bool) -> Int { let x: Int; let y: Int; if c { x = 3; y = x } else { x = 5 }; return y }"),
    VALID("scope shadow",
          "func f(_ c: Bool) -> Int { let x: Int; if c { let x = 5; return x }; x = 1; return x }"),
    INVALID("shadow does not initialize",
          "func f(_ c: Bool) -> Int { let x: Int; if c { let x = 5; _ = x } else { x = 2 }; return x }"),
    VALID("guard initialization",
          "func f(_ c: Bool) -> Int { let x: Int; guard c else { return 0 }; x = 1; return x }"),
    VALID("guard exit assignment",
          "func f(_ c: Bool) -> Int { let x: Int; guard c else { x = 2; return x }; x = 1; return x }"),
    INVALID("guard only on failure",
          "func f(_ c: Bool) -> Int { let x: Int; guard c else { x = 2; return x }; return x }"),
    VALID("condition binding",
          "func f(_ a: Int?) -> Int { let x: Int; if let v = a { x = v } else { x = 0 }; return x }"),
    VALID("guard binding",
          "func f(_ a: Int?) -> Int { let x: Int; guard let v = a else { return 0 }; x = v; return x }"),
    INVALID("condition before init",
          "func f() -> Int { let x: Bool; if x { return 1 }; x = false; return 2 }"),
    VALID("switch default",
          "func f(_ n: Int) -> Int { let x: Int; switch n { case 1: x = 3; default: x = 4 }; return x }"),
    VALID("switch bool",
          "func f(_ c: Bool) -> Int { let x: Int; switch c { case true: x = 1; case false: x = 2 }; return x }"),
    VALID("switch return",
          "func f(_ n: Int) -> Int { let x: Int; switch n { case 1: return 3; default: x = 4 }; return x }"),
    INVALID("switch break missing",
          "func f(_ n: Int) -> Int { let x: Int; switch n { case 1: break; default: x = 4 }; return x }"),
    VALID("switch break assigned",
          "func f(_ n: Int) -> Int { let x: Int; switch n { case 1: x = 7; break; default: x = 4 }; return x }"),
    VALID("enum switch",
          "enum Flag { case a, b }; func f(_ a: Flag) -> Int { let x: Int; switch a { case .a: x = 1; case .b: x = 2 }; return x }"),
    INVALID("while may skip",
          "func f(_ c: Bool) -> Int { var x: Int; while c { x = 1; break }; return x }"),
    INVALID("while repeats constant",
          "func f(_ c: Bool) { let x: Int; while c { x = 1; _ = x } }"),
    VALID("loop exit",
          "func f(_ c: Bool) -> Int { let x: Int; while c { x = 1; return x }; x = 2; return x }"),
    VALID("while true break",
          "func f() -> Int { let x: Int; while true { x = 2; break }; return x }"),
    VALID("repeat mutable",
          "func f(_ c: Bool) -> Int { var x: Int; repeat { x = 1 } while c; return x }"),
    INVALID("repeat constant",
          "func f(_ c: Bool) -> Int { let x: Int; repeat { x = 1 } while c; return x }"),
    VALID("loop local",
          "func f(_ c: Bool) { while c { let x: Int; x = 4; _ = x } }"),
    INVALID("for may skip",
          "func f(_ a: [Int]) -> Int { var x: Int; for n in a { x = n }; return x }"),
    INVALID("for constant repeats",
          "func f(_ a: [Int]) { let x: Int; for n in a { x = n; _ = x } }"),
    VALID("for local constant",
          "func f(_ a: [Int]) { for n in a { let x: Int; x = n; _ = x } }"),
    INVALID("inout read",
          "func change(_ n: inout Int) { n = 2 }; func f() { var x: Int; change(&x) }"),
    VALID("inout assigned",
          "func change(_ n: inout Int) { n = 2 }; func f() { var x: Int; x = 1; change(&x) }"),
    INVALID("inout constant",
          "func change(_ n: inout Int) { n = 2 }; func f() { let x: Int; x = 1; change(&x) }"),
    VALID("optional implicit nil",
          "func f() -> Int? { var x: Int?; return x }"),
    INVALID("let optional pending",
          "func f() -> Int? { let x: Int?; return x }"),
    VALID("let optional assigned",
          "func f() -> Int? { let x: Int?; x = nil; return x }"),
    INVALID("captured before assignment",
          "func f() -> Int { let x: Int; let g: () -> Int = { x }; x = 2; return g() }"),
    VALID("captured after assignment",
          "func f() -> Int { let x: Int; x = 2; let g: () -> Int = { x }; return g() }"),
    INVALID("capture list before assignment",
          "func f() -> Int { let x: Int; let g: () -> Int = { [x] in x }; x = 2; return g() }"),
    INVALID("captured assignment",
          "func f() { let x: Int; let g: () -> Void = { x = 2 }; g() }"),
    VALID("closure local assignment",
          "func f() -> Int { let g: () -> Int = { let x: Int; x = 1; return x }; return g() }"),
    INVALID("tuple duplicate",
          "func f() -> Int { let x: Int; (x,x) = (1,2); return x }"),
    VALID("tuple assignment",
          "func f() -> Int { let x: Int; let y: Int; (x,y) = (1,2); return x + y }"),
    VALID("sequential do",
          "func f() -> Int { let x: Int; do { x = 5 }; return x }"),
    VALID("do catch alternatives",
          "enum E: Error { case bad }; func f(_ c: Bool) -> Int { let x: Int; do { if c { throw E.bad }; x = 1 } catch { x = 2 }; return x }"),
    INVALID("throw after assignment",
          "enum E: Error { case bad }; func f() -> Int { let x: Int; do { x = 1; throw E.bad } catch { x = 2 }; return x }"),
    VALID("repeat false",
          "func f() -> Int { let x: Int; repeat { x = 1 } while false; return x }"),
    INVALID("repeat continue uninitialized",
          "func f(_ c: Bool) -> Int { var x: Int; repeat { if c { continue }; x = 1 } while c; return x }"),
    VALID("break prevents reassignment",
          "func f(_ c: Bool) -> Int { let x: Int; while true { if c { x = 1; break }; x = 2; break }; return x }"),
    INVALID("mixed loop exits",
          "func f(_ c: Bool) -> Int { let x: Int; while true { if c { break }; x = 2; break }; return x }"),
    INVALID("back edge continue",
          "func f(_ c: Bool) -> Int { let x: Int; while true { x = 1; if c { continue }; break }; return x }"),
    INVALID("branch overlap",
          "func f(_ c: Bool) -> Int { let x: Int; if c { x = 1 }; if c { return 1 } else { x = 2 }; return x }"),
    VALID("scope do shadow",
          "func f() -> Int { let x: Int; do { let x = 2; _ = x }; x = 4; return x }"),
    VALID("shorthand optional initialized",
          "func f(_ v: Int?) -> Int { let x: Int?; x = v; if let x { return x }; return 0 }"),
    INVALID("shorthand optional pending",
          "func f() -> Int { let x: Int?; if let x { return x }; return 0 }"),
    INVALID("call before init",
          "func f() -> Int { let g: () -> Int; return g() }"),
    VALID("call after init",
          "func f() -> Int { let g: () -> Int; g = { 2 }; return g() }"),
    INVALID("catch after initialized call",
          "func g() throws {}; func f() -> Int { let x: Int; do { x = 1; try g() } catch { x = 2 }; return x }"),
    VALID("catch before initialized call",
          "func g() throws -> Int { return 1 }; func f() -> Int { let x: Int; do { x = try g() } catch { x = 2 }; return x }"),
    VALID("throwing branch read",
          "enum E: Error { case bad }; func f() -> Int { let x: Int; do { x = 1; throw E.bad } catch { return x }; return 3 }"),
    VALID("if true initialization",
          "func f() -> Int { let x: Int; if true { x = 1 }; return x }"),
    VALID("if false initialization",
          "func f() -> Int { let x: Int; if false { return 0 } else { x = 1 }; return x }"),
    VALID("switch fallthrough shared",
          "func f(_ n: Int) -> Int { let x: Int; switch n { case 1: fallthrough; default: x = 1 }; return x }"),
    INVALID("switch fallthrough overlap",
          "func f(_ n: Int) -> Int { let x: Int; switch n { case 1: x = 2; fallthrough; default: x = 1 }; return x }"),
    INVALID("invalid guard fallthrough",
          "func f(_ c: Bool) -> Int { let x: Int; guard c else { x = 1 }; x = 2; return x }"),
    VALID("top level assignment",
          "let top: Int; top = 3; let another = top"),
    INVALID("top level duplicate",
          "let top: Int; top = 3; top = 4"),
    INVALID("before mutation subscript",
          "func f() -> Int { var a: [Int]; a[0] = 1; return 2 }"),
    INVALID("constant indexed write",
          "func f() -> Int { let a: [Int]; a = [1]; a[0] = 2; return 0 }"),
    VALID("variable indexed write after initialization",
          "func f() { var a: [Int]; a = [1]; a[0] = 2 }"),
    INVALID("constant member write after initialization",
          "struct S { var x: Int }\nfunc f() { let s: S; s = S(x: 1); s.x = 2 }"),
    INVALID("constant tuple element after initialization",
          "func f() { let t: (Int, Int); t = (1, 2); t.0 = 3 }"),
    VALID("reference member after initialization",
          "class Box { var x: Int = 0 }\nfunc f() { let b: Box; b = Box(); b.x = 2 }"),
    INVALID("mutating a value stored by a constant property during init",
          "struct Item { var n: Int }\nstruct Holder { let item: Item\n"
          "init() { self.item = Item(n: 0); self.item.n = 1 } }"),
    INVALID("mutating an element of a constant property during init",
          "struct Holder { let items: [Int]\ninit() { items = [0]; items[0] = 1 } }"),
    INVALID("replacing a constant property with an initializer",
          "struct Holder { let n = 0\ninit() { self.n = 1 } }"),
    VALID("initializing individual elements of a constant property",
          "struct Holder { let pair: (left: Int, right: Int)\ninit() { pair.left = 1; pair.right = 2 } }"),
    VALID("mutating an object stored by a constant property during init",
          "class Item { var n = 0 }\nstruct Holder { let item: Item\n"
          "init() { self.item = Item(); self.item.n = 1 } }"),
    VALID("nonmutating subscript through parameter",
          "struct S { subscript(_ i: Int) -> Int { get { i } nonmutating set {} } }\nfunc f(_ s: S) { s[1] = 2 }"),
    VALID("optional assigned read",
          "func f() -> Int? { var x: Int?; x = 3; return x }"),
    INVALID("switch missing default",
          "func f(_ n: Int) -> Int { let x: Int; switch n { case 1: x = 1 }; return x }"),
    INVALID("switch missing bool",
          "func f(_ c: Bool) -> Int { let x: Int; switch c { case true: x = 1 }; return x }"),
    VALID("switch wildcard",
          "func f(_ n: Int) -> Int { let x: Int; switch n { case 1: x = 1; case _: x = 2 }; return x }"),
    VALID("nested switch loop",
          "func f(_ n: Int) -> Int { let x: Int; while true { switch n { case 1: x = 1; default: x = 2 }; break }; return x }"),
    INVALID("loop branch continue",
          "func f(_ c: Bool) -> Int { let x: Int; while c { if c { x = 2; continue } }; return 0 }"),
    VALID("initialized mutable closure",
          "func f() -> Int { var x: Int; x = 1; let g: () -> Void = { x = 2 }; g(); return x }"),
    INVALID("enum missing case",
          "enum E { case a,b }; func f(_ e:E) -> Int { let x:Int; switch e { case .a: x = 1 }; return x }"),
    INVALID("enum guarded only",
          "enum E { case a,b }; func f(_ e:E,_ c:Bool) -> Int { let x:Int; switch e { case .a where c: x = 1; case .b: x = 2 }; return x }"),
    VALID("enum guarded fallback",
          "enum E { case a,b }; func f(_ e:E,_ c:Bool) -> Int { let x:Int; switch e { case .a where c: x = 1; case .a, .b: x = 2 }; return x }"),
    VALID("enum associated binding",
          "enum E { case value(Int), none }; func f(_ e:E) -> Int { let x:Int; switch e { case .value(let y): x = y; case .none: x = 0 }; return x }"),
    VALID("enum leading let",
          "enum E { case value(Int), none }; func f(_ e:E) -> Int { let x:Int; switch e { case let .value(y): x = y; case .none: x = 0 }; return x }"),
    INVALID("enum partial payload",
          "enum E { case value(Int), none }; func f(_ e:E) -> Int { let x:Int; switch e { case .value(1): x = 1; case .none: x = 0 }; return x }"),
    VALID("enum split payload",
          "enum E { case value(Bool), none }; func f(_ e:E) -> Int { let x:Int; switch e { case .value(true): x = 1; case .value(false): x = 2; case .none: x = 0 }; return x }"),
    VALID("optional some none",
          "func f(_ a:Int?) -> Int { let x:Int; switch a { case .some(let y): x = y; case .none: x = 0 }; return x }"),
    INVALID("optional missing none",
          "func f(_ a:Int?) -> Int { let x:Int; switch a { case .some(let y): x = y }; return x }"),
    INVALID("optional missing some",
          "func f(_ a:Int?) -> Int { let x:Int; switch a { case nil: x = 0 }; return x }"),
    VALID("optional shorthand",
          "func f(_ a:Int?) -> Int { let x:Int; switch a { case let y?: x = y; case nil: x = 0 }; return x }"),
    VALID("optional wildcard case",
          "func f(_ a:Int?) -> Int { let x:Int; switch a { case _?: x = 2; case nil: x = 0 }; return x }"),
    INVALID("optional guarded only",
          "func f(_ a:Int?,_ c:Bool) -> Int { let x:Int; switch a { case .some where c: x = 2; case nil: x = 0 }; return x }"),
    VALID("optional bool split",
          "func f(_ a:Bool?) -> Int { let x:Int; switch a { case .some(true): x = 1; case .some(false): x = 2; case nil: x = 0 }; return x }"),
    INVALID("label bypasses write",
          "func f() -> Int { let x:Int; outer: while true { for _ in [1] { break outer }; x = 1; break }; return x }"),
    VALID("label carries write",
          "func f() -> Int { let x:Int; outer: while true { for _ in [1] { x = 1; break outer }; x = 2; break }; return x }"),
    INVALID("label through switch",
          "func f(_ n:Int) -> Int { let x:Int; outer: while true { switch n { case 0: break outer; default: break }; x = 1; break }; return x }"),
    INVALID("label skips outer write",
          "func f() -> Int { let x:Int; outer: repeat { for _ in [1] { continue outer }; x = 1 } while false; return x }"),
    VALID("label continue carries write",
          "func f() -> Int { let x:Int; outer: repeat { for _ in [1] { x = 1; continue outer }; x = 2 } while false; return x }"),
    INVALID("label outer back edge",
          "func f(_ n:Int) { let x:Int; outer: while true { repeat { x = n; continue outer } while false } }"),
    VALID("label do block",
          "func f(_ b:Bool) -> Int { let x:Int; exit: do { if b { x = 1; break exit }; x = 2 }; return x }"),
    INVALID("label do missing write",
          "func f(_ b:Bool) -> Int { let x:Int; exit: do { if b { break exit }; x = 2 }; return x }"),
    INVALID("label unknown",
          "func f() { while true { break missing } }"),
    VALID("label restart do",
          "func f(_ c:Bool) -> Int { let x:Int; again: do { if c { continue again }; x = 1 }; return x }"),
    INVALID("label restarted do duplicate",
          "func f(_ c:Bool) -> Int { let x:Int; again: do { x = 1; if c { continue again } }; return x }"),
    VALID("optional exhaustive enum",
          "enum Tag { case first, second }; func f(_ t:Tag?) -> Int { let x:Int; switch t { case .first?: x = 1; case .second?: x = 2; case nil: x = 3 }; return x }"),
    INVALID("optional partial enum",
          "enum Tag { case first, second }; func f(_ t:Tag?) -> Int { let x:Int; switch t { case .first?: x = 1; case nil: x = 3 }; return x }"),
    VALID("optional nested cases",
          "enum Tag { case first, second }; func f(_ t:Tag?) -> Int { let x:Int; switch t { case .some(.first): x = 1; case .some(.second): x = 2; case .none: x = 3 }; return x }"),
    INVALID("label invalid continue",
          "func f() { end: if true { continue end } }"),
};

/* Generics tests. */

static const Case generic_cases[] = {
    TYPED("pair memberwise",
        "struct Pair<A, B> { let left: A; let right: B }\n"
        "let result = Pair(left: 42, right: \"value\")\n",
        "result", "Pair<Int, String>"),
    TYPED("pair contextual",
        "struct Pair<A, B> { let left: A; let right: B }\n"
        "let result: Pair<Double, Bool> = Pair(left: 42, right: true)\n",
        "result", "Pair<Double, Bool>"),
    TYPED("pair specialized",
        "struct Pair<A, B> { let left: A; let right: B }\n"
        "let result = Pair<Double, Int>(left: 1, right: 2)\n",
        "result", "Pair<Double, Int>"),
    INVALID("pair wrong arity",
        "struct Pair<A, B> { let left: A; let right: B }\n"
        "let result = Pair<Int>(left: 1, right: 2)\n"),
    INVALID("extra type argument",
        "struct Pair<A, B> { let left: A; let right: B }\n"
        "let result = Pair<Int, Bool, String>(left: 1, right: true)\n"),
    INVALID("nongeneric specialization",
        "struct Item { let n:Int }\n"
        "let result = Item<String>(n:1)\n"),
    INVALID("pair context mismatch",
        "struct Pair<A, B> { let left: A; let right: B }\n"
        "let result: Pair<Int,Bool> = Pair(left: 7, right: \"no\")\n"),
    TYPED("pair explicit init",
        "struct Pair<A, B> { let left: A; let right: B }\n"
        "let result = Pair.init(left: 1, right: true)\n",
        "result", "Pair<Int, Bool>"),
    TYPED("pair implicit init",
        "struct Pair<A, B> { let left: A; let right: B }\n"
        "let result: Pair<String, Bool> = .init(left: \"go\", right: true)\n",
        "result", "Pair<String, Bool>"),
    INVALID("unknown owner parameter",
        "struct Phantom<T> {}\n"
        "let result = Phantom()\n"),
    TYPED("owner seeded by context",
        "struct Phantom<T> {}\n"
        "let result: Phantom<Int> = Phantom()\n",
        "result", "Phantom<Int>"),
    INVALID("partial owner unresolved",
        "struct Missing<A,B> { let a:A }\n"
        "let result = Missing(a:1)\n"),
    TYPED("static owner factory",
        "struct Box<A> { let x:A; static func make(_ x:A) -> Box<A> { Box(x:x) } }\n"
        "let result = Box.make(3)\n",
        "result", "Box<Int>"),
    TYPED("generic enum constructor",
        "enum Payload<Element> { case some(Element) }\n"
        "let result = Payload.some(\"abc\")\n",
        "result", "Payload<String>"),
    TYPED("disconnected fresh owners",
        "struct Pair<A, B> { let left: A; let right: B }\n"
        "let first = Pair(left: 1, right: true)\n"
        "let result = Pair(left: first.right, right: \"b\")\n",
        "result", "Pair<Bool, String>"),
    TYPED("receiver substitution swap",
        "struct Pair<A,B> { let a:A; let b:B; func swap() -> Pair<B,A> { Pair<B,A>(a:b, b:a) } }\n"
        "let result = Pair(a:true,b:3).swap()\n",
        "result", "Pair<Int, Bool>"),
    TYPED("function fresh parameters",
        "func mix<T,U>(_ x: T, with y: U) -> (T, U) { (x, y) }\n"
        "let result = mix(3, with: true)\n",
        "result", "(Int, Bool)"),
    TYPED("function contextual tuple",
        "func mix<T,U>(_ x: T, with y: U) -> (T, U) { (x, y) }\n"
        "let result: (Double, Int) = mix(4, with: 8)\n",
        "result", "(Double, Int)"),
    INVALID("function incorrect labels",
        "func mix<T,U>(_ x: T, with y: U) -> (T, U) { (x, y) }\n"
        "let result = mix(3, other: true)\n"),
    TYPED("method return from context",
        "struct Factory { func make<T>() -> T { fatalError() } }\n"
        "let result: String = Factory().make()\n",
        "result", "String"),
    INVALID("method return missing",
        "struct Factory { func make<T>() -> T { fatalError() } }\n"
        "let result = Factory().make()\n"),
    TYPED("method return optional",
        "struct Factory { func make<T>() -> T { fatalError() } }\n"
        "let result: Int? = Factory().make()\n",
        "result", "Int?"),
    TYPED("method nested result",
        "struct Factory { func make<T>() -> T { fatalError() } }\n"
        "let result: [String] = Factory().make()\n",
        "result", "[String]"),
    TYPED("owner and method context",
        "struct Bag<A> { let a:A; func make<B>() -> (A,B) { fatalError() } }\n"
        "let result: (Bool,String) = Bag(a:true).make()\n",
        "result", "(Bool, String)"),
    INVALID("generic method receiver mismatch",
        "struct Bag<A> { let a:A; func make<B>() -> (A,B) { fatalError() } }\n"
        "let result: (Int,String) = Bag(a:true).make()\n"),
    TYPED("indirect same-type",
        "func same<A: Sequence, B: Sequence>(_ a: A, _ b: B) -> A.Element where A.Element == B.Element { fatalError() }\n"
        "let result = same([1], [2])\n",
        "result", "Int"),
    INVALID("indirect same-type mismatch",
        "func same<A: Sequence, B: Sequence>(_ a: A, _ b: B) -> A.Element where A.Element == B.Element { fatalError() }\n"
        "let result: Int = same([1], [\"x\"])\n"),
    TYPED("projection and param in body",
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func take<S:Source, T>(_ s:S, _ t:T) -> T where S.Item == T { s.value }\n"
        "let result = take(Holder(value:42), 3)\n",
        "result", "Int"),
    TYPED("reversed projection and param",
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func take<S:Source, T>(_ s:S, _ t:T) -> T where T == S.Item { s.value }\n"
        "let result = take(Holder(value:42), 3)\n",
        "result", "Int"),
    TYPED("projection return canonical",
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func pass<S:Source, T>(_ s:S, _ t:T) -> S.Item where S.Item == T { t }\n"
        "let result = pass(Holder(value:42), 3)\n",
        "result", "Int"),
    INVALID("projection disagreement",
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func take<S:Source, T>(_ s:S, _ t:T) -> T where S.Item == T { t }\n"
        "let result = take(Holder(value:42), \"bad\")\n"),
    TYPED("two projected values body",
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func combine<A:Source,B:Source>(_ a:A,_ b:B) -> A.Item where A.Item == B.Item { b.value }\n"
        "let result = combine(Holder(value:42), Holder(value:0))\n",
        "result", "Int"),
    TYPED("projection array return",
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func list<S:Source, T>(_ s:S, _:T) -> [T] where S.Item == T { [s.value] }\n"
        "let result = list(Holder(value:\"x\"), \"abc\")\n",
        "result", "[String]"),
    TYPED("projection associated alias",
        "protocol Source { associatedtype Item }\n"
        "struct Key<X>: Source { typealias Item = X }\n"
        "func get<S:Source>(_ s:S) -> S.Item { fatalError() }\n"
        "let result = get(Key<Int>())\n",
        "result", "Int"),
    TYPED("projection nested source",
        "protocol Source { associatedtype Item }\n"
        "struct Key<X>: Source { typealias Item = X }\n"
        "func get<S:Source>(_ s:S) -> S.Item.Item where S.Item:Source { fatalError() }\n"
        "let result = get(Key<Key<Bool>>())\n",
        "result", "Bool"),
    INVALID("projection nested mismatch",
        "protocol Source { associatedtype Item }\n"
        "struct Key<X>: Source { typealias Item = X }\n"
        "func get<S:Source>(_ s:S) -> S.Item.Item where S.Item:Source { fatalError() }\n"
        "let result = get(Key<String>())\n"),
    TYPED("protocol Self requirement",
        "protocol Source { associatedtype Item; func read() -> Self.Item }\n"
        "struct One: Source { func read() -> Int { 1 } }\n"
        "func extract<S: Source>(_ s:S) -> S.Item { s.read() }\n"
        "let result = extract(One())\n",
        "result", "Int"),
    TYPED("protocol Self returns",
        "protocol Copying { func copy() -> Self }\n"
        "struct Unit:Copying { func copy() -> Unit { self } }\n"
        "func duplicate<X:Copying>(_ x:X) -> X { x.copy() }\n"
        "let result = duplicate(Unit())\n",
        "result", "Unit"),
    TYPED("associated default",
        "protocol Values { associatedtype Element = String }\n"
        "struct Names:Values {}\n"
        "func extract<V:Values>(_ v:V) -> V.Element { fatalError() }\n"
        "let result = extract(Names())\n",
        "result", "String"),
    TYPED("associated inherited",
        "protocol Base { associatedtype Element }\n"
        "protocol Child:Base {}\n"
        "struct Value:Child { typealias Element = Bool }\n"
        "func extract<V:Child>(_ v:V) -> V.Element { fatalError() }\n"
        "let result = extract(Value())\n",
        "result", "Bool"),
    TYPED("associated return array",
        "protocol Batch { associatedtype Item; func read() -> [Item] }\n"
        "struct Group:Batch { func read() -> [Int] { [1] } }\n"
        "func extract<B:Batch>(_ b:B) -> B.Item { fatalError() }\n"
        "let result = extract(Group())\n",
        "result", "Int"),
    TYPED("associated through argument",
        "protocol Sink { associatedtype Item; func send(_ x: Item) }\n"
        "struct Port:Sink { func send(_ x: String) {} }\n"
        "func extract<S:Sink>(_ s:S) -> S.Item { fatalError() }\n"
        "let result = extract(Port())\n",
        "result", "String"),
    TYPED("associated generic array",
        "protocol Batch { associatedtype Item; func read() -> [Item] }\n"
        "struct Group<V>:Batch { let values:[V]; func read() -> [V] { values } }\n"
        "func extract<B:Batch>(_ b:B) -> B.Item { fatalError() }\n"
        "let result = extract(Group(values:[true]))\n",
        "result", "Bool"),
    TYPED("generic init labeled",
        "struct Box<A> { let a:A; init(_ a:A) {self.a=a} }\n"
        "let result = Box(3)\n",
        "result", "Box<Int>"),
    TYPED("generic init method",
        "struct Box<A> { let a:A; init<B>(_ x:B, map:(B)->A) {a=map(x)} }\n"
        "let result = Box(7) { _ in true }\n",
        "result", "Box<Bool>"),
    TYPED("generic init inferred projection",
        "struct Box<A> { init<S:Sequence>(_ s:S) where S.Element == A {} }\n"
        "let result = Box([1,2])\n",
        "result", "Box<Int>"),
    INVALID("generic init bad projection",
        "struct Box<A> { init<S:Sequence>(_ s:S) where S.Element == A {} }\n"
        "let result = Box<Bool>([1,2])\n"),
    INVALID("owner constrained init",
        "protocol Tag {}\n"
        "struct Box<A:Tag> { let value:A }\n"
        "let result = Box(value:1)\n"),
    INVALID("owner where init",
        "struct Box<A:Sequence> where A.Element == Int { let value:A }\n"
        "let result = Box(value:[\"x\"])\n"),
    TYPED("owner where positive",
        "struct Box<A:Sequence> where A.Element == Int { let value:A }\n"
        "let result = Box(value:[1])\n",
        "result", "Box<[Int]>"),
    INVALID("unresolved free generic",
        "func make<T>() -> T { fatalError() }\n"
        "let result = make()\n"),
    TYPED("contextual free generic",
        "func make<T>() -> T { fatalError() }\n"
        "let result: Bool = make()\n",
        "result", "Bool"),
    TYPED("trailing closure defaults",
        "func transform<T,U>(_ x:T, flag:Bool = true, body:(T)->U) -> U { body(x) }\n"
        "let result = transform(5) { _ in \"abc\" }\n",
        "result", "String"),
    TYPED("trailing optional before required",
        "func choose<T>(first: (() -> Int)? = nil, body: () -> T) -> T { body() }\n"
        "let result = choose { \"abc\" }\n",
        "result", "String"),
    TYPED("trailing two labels",
        "func compose<A,B>(first:()->A, second:(A)->B) -> B { second(first()) }\n"
        "let result = compose { 1 } second: { _ in true }\n",
        "result", "Bool"),
    INVALID("trailing wrong second label",
        "func compose<A,B>(first:()->A, second:(A)->B) -> B { second(first()) }\n"
        "let result = compose { 1 } wrong: { _ in true }\n"),
    TYPED("contextual closure return",
        "func fold<T>(_ x:T, apply:(T)->T) -> T { apply(x) }\n"
        "let result = fold(3) { $0 }\n",
        "result", "Int"),
    TYPED("where sequence init",
        "func item<T,U>(_ x:T, item:U) -> U where T:Sequence, T.Element == U { item }\n"
        "let result = item([\"x\"], item:\"z\")\n",
        "result", "String"),
    INVALID("explicit generic func specialization",
        "func id<T>(_ x:T) -> T { x }\n"
        "let result = id<Int>(1)\n"),
    INVALID("where subtype invalid",
        "struct Bad {}\n"
        "func pair<T,U>(_ t:T,_ u:U) -> U where T:Hashable,U:Equatable {u}\n"
        "let result = pair(1,Bad())\n"),
    TYPED("generic delayed shorthand closure",
        "enum Hue { case red, blue }\n"
        "func choose<T>(_ a: () -> T, second: () -> T) -> T { a() }\n"
        "let result = choose { .red } second: { Hue.blue }\n",
        "result", "Hue"),
    TYPED("generic trailing shorthand",
        "enum Hue { case red, blue }\n"
        "func choose<T>(_ a: () -> T, second: () -> T) -> T { a() }\n"
        "let result = choose { Hue.red } second: { .blue }\n",
        "result", "Hue"),
    INVALID("generic unresolved shorthand",
        "enum Hue { case red, blue }\n"
        "func choose<T>(_ a: () -> T, second: () -> T) -> T { a() }\n"
        "let result = choose { .red } second: { .blue }\n"),
    TYPED("generic late context",
        "struct Factory { func make<T>() -> T { fatalError() } }\n"
        "func first<T>(_ a: T, _ b:T) -> T { a }\n"
        "let result = first(Factory().make(), 7)\n",
        "result", "Int"),
    TYPED("generic late string",
        "struct Factory { func make<T>() -> T { fatalError() } }\n"
        "func first<T>(_ a: T, _ b:T) -> T { a }\n"
        "let result = first(Factory().make(), \"abc\")\n",
        "result", "String"),
    INVALID("generic late missing",
        "struct Factory { func make<T>() -> T { fatalError() } }\n"
        "func first<T>(_ a: T, _ b:T) -> T { a }\n"
        "let result = first(Factory().make(), Factory().make())\n"),
    TYPED("generic direct witness",
        "protocol Record { associatedtype Entry; func read() -> Entry }\n"
        "struct Page:Record { func read() -> Int { 0 } }\n"
        "let result: Page.Entry = 1\n",
        "result", "Int"),
    TYPED("generic handler witness",
        "protocol Flow { associatedtype Item; func emit(_ f: (Item) -> Bool) }\n"
        "struct Run:Flow { func emit(_ f: (String) -> Bool) {} }\n"
        "func get<F:Flow>(_ f:F) -> F.Item { fatalError() }\n"
        "let result = get(Run())\n",
        "result", "String"),
    TYPED("generic tuple witness",
        "protocol Pairing { associatedtype First; associatedtype Second; func read() -> (First,Second) }\n"
        "struct Value:Pairing { func read() -> (Bool,Int) { (true,2) } }\n"
        "func get<P:Pairing>(_ p:P) -> (P.Second, P.First) { fatalError() }\n"
        "let result = get(Value())\n",
        "result", "(Int, Bool)"),
    TYPED("generic transitive equality",
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func get<A:Source, B:Source, T>(_ a:A,_ b:B,_ x:T) -> T where A.Item == B.Item, B.Item == T { a.value }\n"
        "let result = get(Holder(value:1), Holder(value:2), 3)\n",
        "result", "Int"),
    INVALID("generic transitive violation",
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func get<A:Source, B:Source, T>(_ a:A,_ b:B,_ x:T) -> T where A.Item == B.Item, B.Item == T { a.value }\n"
        "let result = get(Holder(value:1), Holder(value:\"x\"), 3)\n"),
    TYPED("generic owner equality body",
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "struct Wrap<A:Source,B> where A.Item == B { let source:A; let other:B; func read() -> B {source.value} }\n"
        "let result = Wrap(source:Holder(value:true),other:false).read()\n",
        "result", "Bool"),
    INVALID("generic unresolved static",
        "struct Holder<A> { static func answer() -> Int { 1 } }\n"
        "let result = Holder.answer()\n"),
    TYPED("generic unresolved static constrained",
        "struct Holder<A> { static func answer() -> A { fatalError() } }\n"
        "let result: String = Holder.answer()\n",
        "result", "String"),
    TYPED("generic nested optional witness",
        "protocol Source { associatedtype Item; func get() -> Item? }\n"
        "struct Group:Source { func get() -> Bool? { true } }\n"
        "func take<A:Source>(_ s:A) -> A.Item { fatalError() }\n"
        "let result = take(Group())\n",
        "result", "Bool"),
    TYPED("generic array receiver",
        "struct Record<A,B> { let value:A; let meta:B; func pair() -> (A,B) { (value,meta) } }\n"
        "let result = Record(value:[1,2],meta:[true]).pair()\n",
        "result", "([Int], [Bool])"),
    TYPED("protocol inherited inferred result",
        "protocol Root { associatedtype Item; func value() -> Item }\n"
        "protocol Inner:Root {}\n"
        "protocol Leaf:Inner {}\n"
        "struct Value:Leaf { func value() -> Int { 7 } }\n"
        "func get<S:Leaf>(_ s:S) -> S.Item { fatalError() }\n"
        "let result = get(Value())\n",
        "result", "Int"),
    TYPED("protocol inherited member body",
        "protocol Root { associatedtype Item; func value() -> Item }\n"
        "protocol Inner:Root {}\n"
        "protocol Leaf:Inner {}\n"
        "struct Value:Leaf { func value() -> Int { 7 } }\n"
        "func get<S:Leaf>(_ s:S) -> S.Item { s.value() }\n"
        "let result = get(Value())\n",
        "result", "Int"),
    TYPED("projection where member",
        "protocol Sized { var size:Int { get } }\n"
        "struct Small:Sized { let size:Int }\n"
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func measure<S:Source>(_ s:S) -> Int where S.Item:Sized { s.value.size }\n"
        "let result = measure(Holder(value:Small(size:1)))\n",
        "result", "Int"),
    TYPED("projection where bound forwarded",
        "protocol Sized { var size:Int { get } }\n"
        "struct Small:Sized { let size:Int }\n"
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func size<T:Sized>(_ t:T) -> Int { t.size }\n"
        "func measure<S:Source>(_ s:S) -> Int where S.Item:Sized { size(s.value) }\n"
        "let result = measure(Holder(value:Small(size:1)))\n",
        "result", "Int"),
    INVALID("projection missing bound forwarded",
        "protocol Sized { var size:Int { get } }\n"
        "struct Small:Sized { let size:Int }\n"
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func size<T:Sized>(_ t:T) -> Int { t.size }\n"
        "func measure<S:Source>(_ s:S) -> Int { size(s.value) }\n"),
    TYPED("projection associated bound member",
        "protocol Sized { var size:Int { get } }\n"
        "struct Small:Sized { let size:Int }\n"
        "protocol Base { associatedtype Item: Sized; var value:Item { get } }\n"
        "struct Sample: Base { let value:Small }\n"
        "func measure<S:Base>(_ s:S) -> Int { s.value.size }\n"
        "let result = measure(Sample(value:Small(size:1)))\n",
        "result", "Int"),
    TYPED("projection associated bound forwarded",
        "protocol Sized { var size:Int { get } }\n"
        "struct Small:Sized { let size:Int }\n"
        "protocol Base { associatedtype Item: Sized; var value:Item { get } }\n"
        "struct Sample: Base { let value:Small }\n"
        "func size<T:Sized>(_ t:T) -> Int { t.size }\n"
        "func measure<S:Base>(_ s:S) -> Int { size(s.value) }\n"
        "let result = measure(Sample(value:Small(size:1)))\n",
        "result", "Int"),
    TYPED("equality bound before",
        "protocol Sized { var size:Int { get } }\n"
        "struct Small:Sized { let size:Int }\n"
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func measure<S:Source,T>(_ s:S,_ x:T) -> Int where S.Item:Sized, S.Item == T { x.size }\n"
        "let result = measure(Holder(value:Small(size:1)), Small(size:2))\n",
        "result", "Int"),
    TYPED("equality bound after",
        "protocol Sized { var size:Int { get } }\n"
        "struct Small:Sized { let size:Int }\n"
        "protocol Source { associatedtype Item; var value: Item { get } }\n"
        "struct Holder<X>: Source { let value: X }\n"
        "func measure<S:Source,T>(_ s:S,_ x:T) -> Int where S.Item == T, S.Item:Sized { x.size }\n"
        "let result = measure(Holder(value:Small(size:1)), Small(size:2))\n",
        "result", "Int"),
    INVALID("generic direct same type",
        "func same<T,U>(_ a:T, _ b:U) -> T where T == U { b }\n"),
    INVALID("generic redundant fixed parameter",
        "func same<T>(_ a:T) -> T where T == Int { a }\n"),
    TYPED("constrained extension equal params",
        "struct Pair<A,B> { let lhs:A; let rhs:B }\n"
        "extension Pair where A == B { func first() -> A { rhs } }\n"
        "let result = Pair(lhs:1,rhs:2).first()\n",
        "result", "Int"),
    INVALID("constrained extension mismatch",
        "struct Pair<A,B> { let lhs:A; let rhs:B }\n"
        "extension Pair where A == B { func first() -> A { rhs } }\n"
        "let result = Pair(lhs:true,rhs:2).first()\n"),
    TYPED("generic nested witness alias",
        "struct Box<T> { let value:T }\n"
        "protocol Source { associatedtype Item; func read() -> Box<Item> }\n"
        "struct Flags:Source { func read() -> Box<Bool> { Box(value:true) } }\n"
        "func get<S:Source>(_ s:S) -> S.Item { s.read().value }\n"
        "let result = get(Flags())\n",
        "result", "Bool"),
    TYPED("generic empty array default",
        "struct Box<T> { let value:T }\n"
        "let result = Box(value:[])\n",
        "result", "Box<[Any]>"),
    INVALID("generic descriptor shape invalid",
        "struct Box<T> { let value:T }\n"
        "let result = Box<Int,Bool>.init(value:1)\n"),
    TYPED("generic owner and contextual inner",
        "struct Box<T> { let value:T }\n"
        "func make<A>() -> A {fatalError()}\n"
        "let result:Box<Bool> = Box(value:make())\n",
        "result", "Box<Bool>"),
    TYPED("generic alias witness owner",
        "struct Box<T> { let value:T }\n"
        "protocol Base { associatedtype Item }\n"
        "struct Holder<V>:Base { typealias Item = Box<V> }\n"
        "func get<A:Base>(_ a:A) -> A.Item { fatalError() }\n"
        "let result = get(Holder<Bool>())\n",
        "result", "Box<Bool>"),
};

/* Context tests. */
static const Case context_cases[] = {
    TYPED("optional-leaf",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer = \\Root.leaf?.n", "answer", "any KeyPath<Root, Int?> & Sendable"),
    TYPED("optional-keypath-function",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer: (Root) -> Int? = \\.leaf?.n", "answer", "(Root) -> Int?"),
    INVALID("reject-optional-path-loss",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer: KeyPath<Root, Int> = \\.leaf?.n"),
    TYPED("forced-leaf",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer = \\Root.leaf!.n", "answer", "any WritableKeyPath<Root, Int> & Sendable"),
    TYPED("optional-map-path",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let roots: [Root] = []\n"
        "let answer = roots.map(\\.leaf?.n)", "answer", "[Int?]"),
    TYPED("optional-keypath-root",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer: KeyPath<Root, Int?>? = \\.leaf?.n", "answer", "KeyPath<Root, Int?>?"),
    TYPED("subscript-path",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer = \\Root.values[0]", "answer", "any WritableKeyPath<Root, Int> & Sendable"),
    TYPED("dict-path",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer = \\Root.map[\"k\"]", "answer", "any WritableKeyPath<Root, Int?> & Sendable"),
    INVALID("invalid-array-path-index",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer = \\Root.values[\"x\"]"),
    INVALID("invalid-dictionary-path-index",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer = \\Root.map[1]"),
    INVALID("wrong-identifier-path-index",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let i = \"no\"\n"
        "let answer = \\Root.values[i]"),
    VALID("keypath-subscript",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "func f(_ x: Root) -> Int? { x[keyPath: \\.leaf?.n] }"),
    INVALID("keypath-of-immutable",
        "struct Leaf { var n: Int }\n"
        "struct Root { var leaf: Leaf?; var values: [Int]; var map: [String:Int] }\n"
        "let answer: WritableKeyPath<Root, Int?> = \\.leaf?.n"),
    TYPED("optional-path-to-class",
        "final class Item { var n = 0 }\n"
        "struct Bucket { let item: Item? }\n"
        "let answer = \\Bucket.item?.n", "answer", "any KeyPath<Bucket, Int?> & Sendable"),
    TYPED("keypath-optional-array",
        "struct Text { var values: [Int]? }\n"
        "let answer = \\Text.values?[0]", "answer", "any KeyPath<Text, Int?> & Sendable"),
    TYPED("keypath-array-count",
        "struct Names { var text: [Int] }\n"
        "let answer = \\Names.text.count", "answer", "any KeyPath<Names, Int> & Sendable"),
    TYPED("keypath-of-custom-subscript",
        "struct Grid { subscript(_ i: Int) -> String { \"ok\" } }\n"
        "let answer = \\Grid.[1]", "answer", "any KeyPath<Grid, String> & Sendable"),
    TYPED("keypath-root-typed",
        "struct Text { var n: Int }\n"
        "let answer: (Text) -> Int = \\.n", "answer", "(Text) -> Int"),
    TYPED("nested-dict",
        "let d: [String: Int?] = [:]\n"
        "let answer = d[\"k\"]", "answer", "Int??"),
    TYPED("nested-optional-dict",
        "let d: [String: Int?]? = nil\n"
        "let answer = d?[\"k\"]", "answer", "Int??"),
    INVALID("dict-label",
        "let d = [1: 2]\n"
        "let answer = d[key: 1]"),
    INVALID("dict-default-label",
        "let d = [1: 2]\n"
        "let answer = d[key: 1, default: 0]"),
    INVALID("array-label",
        "let answer = [1, 2][at: 0]"),
    INVALID("array-bad-index",
        "let answer = [1, 2][false]"),
    TYPED("dict-optional-default",
        "let d: [String:Int]? = nil\n"
        "let answer = d?[\"k\", default: 7]", "answer", "Int?"),
    TYPED("array-range-slice",
        "let answer = [1, 2, 3][0..<2]", "answer", "ArraySlice<Int>"),
    TYPED("array-range-inclusive",
        "let answer = [1, 2, 3][0...2]", "answer", "ArraySlice<Int>"),
    TYPED("dict-default-infer",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue = [\"a\": .red][\"a\", default: .blue]", "answer", "Hue"),
    TYPED("dict-context-sub",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue? = [\"a\": .red][\"a\"]", "answer", "Hue?"),
    TYPED("array-context-sub",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue = [.red, .blue][0]", "answer", "Hue"),
    TYPED("optional-map-enum",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let a: [Int]? = nil\n"
        "let answer: [Hue]? = a?.map { _ in .red }", "answer", "[Hue]?"),
    TYPED("optional-chain-default",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let x: Hue? = nil\n"
        "let answer = x ?? .blue.mix(.red)", "answer", "Hue"),
    TYPED("coalesce-implicit",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue = .none ?? .red", "answer", "Hue"),
    TYPED("optional-direct-chain",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue? = .red.mix(.blue).mix(.red)", "answer", "Hue?"),
    INVALID("optional-force-chain",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue = .some(.blue)!"),
    TYPED("optional-sub-context",
        "struct Choice { func pick() -> Int { 1 }; func pick() -> String { \"s\" }; subscript(_ i: Int) -> String { \"s\" }; subscript(_ i: Int) -> Int { i } }\n"
        "let source: Choice? = nil\n"
        "let answer: String? = source?[1]", "answer", "String?"),
    TYPED("optional-call-context",
        "struct Choice { func pick() -> Int { 1 }; func pick() -> String { \"s\" }; subscript(_ i: Int) -> String { \"s\" }; subscript(_ i: Int) -> Int { i } }\n"
        "let source: Choice? = nil\n"
        "let answer: Int? = source?.pick()", "answer", "Int?"),
    TYPED("optional-call-coalesce",
        "struct Choice { func pick() -> Int { 1 }; func pick() -> String { \"s\" }; subscript(_ i: Int) -> String { \"s\" }; subscript(_ i: Int) -> Int { i } }\n"
        "let source: Choice? = nil\n"
        "let answer: String = source?.pick() ?? \"default\"", "answer", "String"),
    TYPED("optional-sub-coalesce",
        "struct Choice { func pick() -> Int { 1 }; func pick() -> String { \"s\" }; subscript(_ i: Int) -> String { \"s\" }; subscript(_ i: Int) -> Int { i } }\n"
        "let source: Choice? = nil\n"
        "let answer: Int = source?[1] ?? 2", "answer", "Int"),
    TYPED("optional-sub-chain",
        "let a: [[Int]]? = nil\n"
        "let answer = a?[1][0]", "answer", "Int?"),
    INVALID("chain-needs-second-mark",
        "struct Root { var text: String? }\n"
        "let a: Root? = nil\n"
        "let answer = a?.text.count"),
    TYPED("chain-unwrapped",
        "struct Root { var text: String }\n"
        "let a: Root? = nil\n"
        "let answer = a?.text.count", "answer", "Int?"),
    INVALID("chain-extra-marker",
        "struct Root { var text: String }\n"
        "let a: Root? = nil\n"
        "let answer = a?.text?.count"),
    INVALID("chain-after-subscript",
        "let a: [String:Int]? = nil\n"
        "let answer = a?[\"k\"].description"),
    TYPED("chain-after-subscript-correct",
        "let a: [String:Int]? = nil\n"
        "let answer = a?[\"k\"]?.description", "answer", "String?"),
    TYPED("optional-nil-default",
        "let a: Int? = 2\n"
        "let answer = a ?? nil", "answer", "Int?"),
    TYPED("optional-nested-default",
        "let a: Int?? = nil\n"
        "let answer = a ?? 1", "answer", "Int?"),
    TYPED("nonoptional-coalesce",
        "let x: Int = 1\n"
        "let answer = x ?? 2", "answer", "Int"),
    TYPED("typed-nil-lhs",
        "let answer: Int = nil ?? 42", "answer", "Int"),
    INVALID("wrong-coalesce",
        "let x: Int? = 2\n"
        "let answer = x ?? \"bad\""),
    TYPED("if-with-binding",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let n: Int? = 4\n"
        "let answer = if let value = n { value + 1 } else { 0 }", "answer", "Int"),
    INVALID("if-binding-outside",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let n: Int? = 4\n"
        "let answer = if let value = n { value + 1 } else { value }"),
    INVALID("if-binding-not-optional",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let n = 4\n"
        "let answer = if let value = n { value } else { 0 }"),
    INVALID("if-chained-else",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = if true { 2 } else if false { \"no\" } else { 3 }"),
    INVALID("if-last-else-wrong",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue = if true { .red } else if true { .blue } else { 1 }"),
    TYPED("if-last-else",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue = if true { .red } else if false { .blue } else { .blue.mix(.red) }", "answer", "Hue"),
    INVALID("if-member-before",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = if true { .red } else { Hue.blue }"),
    INVALID("if-member-after",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = if true { Hue.red } else { .blue }"),
    INVALID("if-no-else",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = if true { 2 }"),
    INVALID("if-many-exprs",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = if true { 1; 2 } else { 3 }"),
    INVALID("if-empty",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = if true { } else { 2 }"),
    TYPED("if-nil",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue? = if true { nil } else { .red }", "answer", "Hue?"),
    TYPED("ternary-bare-nil",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = true ? nil : 3", "answer", "Int?"),
    TYPED("ternary-empty-nil",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = false ? 3 : nil", "answer", "Int?"),
    TYPED("ternary-implicit",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = false ? .red : Hue.blue", "answer", "Hue"),
    INVALID("ternary-missing-base",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = true ? .red : .blue"),
    TYPED("ternary-collection",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = false ? [.red] : [Hue.blue]", "answer", "[Hue]"),
    TYPED("ternary-tuple",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = false ? (.red, 4) : (Hue.blue, 2)", "answer", "(Hue, Int)"),
    TYPED("empty-opt-array",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: [Hue]? = []", "answer", "[Hue]?"),
    TYPED("empty-opt-dictionary",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: [Int:Hue]? = [:]", "answer", "[Int: Hue]?"),
    TYPED("tuple-optional",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: (Hue,Int)? = (.blue, 1)", "answer", "(Hue, Int)?"),
    TYPED("nested-array",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = [[.red], [Hue.blue]]", "answer", "[[Hue]]"),
    TYPED("nested-dict",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = [\"self\":[.red], \"other\":[Hue.blue]]", "answer", "[String: [Hue]]"),
    TYPED("collection-nil",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = [1, nil, 2]", "answer", "[Int?]"),
    TYPED("dict-nil",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer = [\"a\":nil, \"b\":1]", "answer", "[String: Int?]"),
    TYPED("array-optional-context",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: [Hue?] = [.red, nil, .none, .some(.blue)]", "answer", "[Hue?]"),
    TYPED("multi-statement",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { x in let y = x + 1; return y * 2 }", "answer", "Int"),
    INVALID("multi-return-nil",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { x in if x > 0 { return nil }; return x }"),
    TYPED("multi-return-typed",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer: Int? = apply(4) { x in if x > 0 { return nil }; return x }", "answer", "Int?"),
    TYPED("multi-statement-void",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { x in let y = x + 1; _ = y }", "answer", "Void"),
    TYPED("multi-branch",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { x in if x > 0 { \"yes\" } else { \"no\" } }", "answer", "String"),
    TYPED("multi-switch",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { x in switch x { case 0: 1; default: x } }", "answer", "Int"),
    INVALID("wrong-closure-signature",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { (x: String) in x }"),
    INVALID("missing-closure-return",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer: Int = apply(4) { x in let y = x; y }"),
    INVALID("incomplete-return",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { x in if x > 0 { return x } }"),
    INVALID("mixed-return",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { x in if x > 0 { return x }; return \"no\" }"),
    TYPED("closure-guard",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { x in guard x > 0 else { return 1 }; return x }", "answer", "Int"),
    INVALID("closure-silent",
        "func apply<T>(_ x: Int, _ body: (Int) -> T) -> T { body(x) }\n"
        "let answer = apply(4) { 2 }"),
    TYPED("both-implicit-add",
        "struct Token { let n: Int; static let one = Token(n: 1); static func + (lhs: Token, rhs: Token) -> Token { lhs }; static func + (lhs: Token, rhs: Int) -> Token { lhs } }\n"
        "let answer: Token = .one + .one", "answer", "Token"),
    TYPED("mixed-add",
        "struct Token { let n: Int; static let one = Token(n: 1); static func + (lhs: Token, rhs: Token) -> Token { lhs }; static func + (lhs: Token, rhs: Int) -> Token { lhs } }\n"
        "let answer: Token = .one + 2", "answer", "Token"),
    TYPED("other-side-overload",
        "struct Token { let n: Int; static let one = Token(n: 1); static func + (lhs: Token, rhs: Token) -> Token { lhs }; static func + (lhs: Token, rhs: Int) -> Token { lhs } }\n"
        "let answer = Token.one + .one", "answer", "Token"),
    INVALID("bad-operator-arg",
        "struct Token { let n: Int; static let one = Token(n: 1); static func + (lhs: Token, rhs: Token) -> Token { lhs }; static func + (lhs: Token, rhs: Int) -> Token { lhs } }\n"
        "let answer = Token.one + true"),
    TYPED("bare-op",
        "struct Token { let n: Int; static let one = Token(n: 1); static func + (lhs: Token, rhs: Token) -> Token { lhs }; static func + (lhs: Token, rhs: Int) -> Token { lhs } }\n"
        "let answer: (Token, Int) -> Token = (+)", "answer", "(Token, Int) -> Token"),
    TYPED("overloaded-reduce",
        "struct Token { let n: Int; static let one = Token(n: 1); static func + (lhs: Token, rhs: Token) -> Token { lhs }; static func + (lhs: Token, rhs: Int) -> Token { lhs } }\n"
        "let answer = [1, 2, 3].reduce(Token.one, +)", "answer", "Token"),
    TYPED("optional-shorthand-add",
        "struct Token { let n: Int; static let one = Token(n: 1); static func + (lhs: Token, rhs: Token) -> Token { lhs }; static func + (lhs: Token, rhs: Int) -> Token { lhs } }\n"
        "let answer: Token? = .one + .one", "answer", "Token?"),
    TYPED("auto-multi-return",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: [Hue] = [1, 2].map { x in let y = x + 1; if y > 1 { return .red }; return .blue }", "answer", "[Hue]"),
    TYPED("mapped-before-filter",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: [Hue] = [1, 2].map { _ in .red }.filter { _ in true }", "answer", "[Hue]"),
    TYPED("filter-before-map",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: [Hue] = [1,2].filter { $0 > 0 }.map { _ in .blue }", "answer", "[Hue]"),
    TYPED("ternary-implicit-context",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: Hue = true ? .blue : .red", "answer", "Hue"),
    TYPED("multiple-trailing",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "func choose<T>(_ a: () -> T, second: () -> T) -> T { a() }\n"
        "let answer: Hue = choose { .red } second: { .blue }", "answer", "Hue"),
    TYPED("multi-trailing-no-context",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "func choose<T>(_ a: () -> T, second: () -> T) -> T { a() }\n"
        "let answer = choose { .red } second: { Hue.blue }", "answer", "Hue"),
    INVALID("multi-trailing-wrong-class",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "func choose<T>(_ a: () -> T, second: () -> T) -> T { a() }\n"
        "let answer: Hue = choose { .red } second: { 2 }"),
    INVALID("multi-trailing-wrong-label",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "func choose<T>(_ a: () -> T, second: () -> T) -> T { a() }\n"
        "let answer: Hue = choose { .red } last: { .blue }"),
    TYPED("nested-closure",
        "enum Hue { case red, blue; func mix(_ h: Hue) -> Hue { h } }\n"
        "let answer: [[Hue]] = [[1]].map { row in row.map { _ in .red } }", "answer", "[[Hue]]"),
    INVALID("weak-no-source",
        "let answer = { [weak missing] in 1 }"),
    INVALID("capture-missing",
        "let answer: () -> Int = { [missing] in 1 }"),
    INVALID("duplicate-capture",
        "let n = 2\n"
        "let answer = { [n, n] in n }"),
    INVALID("duplicate-closure-name",
        "let answer: (Int, Int) -> Int = { x, x in x }"),
    INVALID("closure-context-shorthand",
        "let answer: (Int, Int) -> Int = { $0 }"),
    INVALID("closure-annotated-mismatch",
        "let answer: (Int) -> Int = { (x: Int) -> String in \"x\" }"),
    INVALID("closure-conditional-mixed",
        "let answer: (Bool) -> Int = { x in if x { 2 } else { \"x\" } }"),
    TYPED("closure-optional-parameter",
        "let answer: (Int) -> String? = { n in if n == 1 { nil } else { \"x\" } }", "answer", "(Int) -> String?"),
    INVALID("keypath-nested-method",
        "struct Box { func value() -> Int { 1 } }\n"
        "let answer = \\Box.value"),
    TYPED("implicit-step-value",
        "struct Cell { static var make: Builder { Builder() } }\n"
        "struct Builder { func build(_ n:Int) -> Cell { Cell() } }\n"
        "let answer: Cell = .make.build(2)", "answer", "Cell"),
    TYPED("implicit-step-factory",
        "struct Cell { static func make() -> Builder { Builder() } }\n"
        "struct Builder { func build(_ n:Int) -> Cell { Cell() } }\n"
        "let answer: Cell = .make().build(2)", "answer", "Cell"),
    TYPED("implicit-step-subscript",
        "struct Cell { static let values: [Cell] = [Cell()] }\n"
        "let answer: Cell = .values[0]", "answer", "Cell"),
    INVALID("implicit-step-bad",
        "struct Cell { static func make() -> Builder { Builder() } }\n"
        "struct Builder { func build(_ n:Int) -> Int { n } }\n"
        "let answer: Cell = .make().build(2)"),
    TYPED("sendable immutable path",
          "struct Item { let value:String };let result = \\Item.value", "result", "any KeyPath<Item, String> & Sendable"),
    TYPED("sendable mutable path",
          "struct Item { var value:Bool };let result = \\Item.value", "result", "any WritableKeyPath<Item, Bool> & Sendable"),
    TYPED("sendable reference path",
          "final class Item { var value: Int = 4 };let result = \\Item.value", "result", "any ReferenceWritableKeyPath<Item, Int> & Sendable"),
    TYPED("key path erased by annotation",
          "struct Item { var value:Int };let result: KeyPath<Item,Int> = \\Item.value", "result", "KeyPath<Item, Int>"),
    TYPED("writable erased by annotation",
          "struct Item { var value:Int };let result: WritableKeyPath<Item,Int> = \\.value", "result", "WritableKeyPath<Item, Int>"),
    TYPED("key path sendable annotation",
          "struct Item { var value:Int };let result: any KeyPath<Item,Int> & Sendable = \\Item.value", "result", "any KeyPath<Item, Int> & Sendable"),
    TYPED("named index is sendable",
          "struct Item { var values:[Int] };let i=0;let result = \\Item.values[i]", "result", "any WritableKeyPath<Item, Int> & Sendable"),
    INVALID("generic unconstrained capture",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable>(_ t:T) { let _: any KeyPath<Bag<T>,Int?> & Sendable = \\Bag<T>.map[t] }"),
    VALID("generic sendable capture",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable & Sendable>(_ t:T) { let _: any KeyPath<Bag<T>,Int?> & Sendable = \\Bag<T>.map[t] }"),
    VALID("generic ordinary capture",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable>(_ t:T) { let _: WritableKeyPath<Bag<T>,Int?> = \\Bag<T>.map[t] }"),
    VALID("overloaded key path sendable call",
          "struct Grid { subscript(_ i:Int) -> String { \"ok\" }; subscript(_ s:String) -> Bool { get { true } set {} } };func use(_ p: any KeyPath<Grid,String> & Sendable) {};use(\\Grid.[1])"),
    TYPED("overloaded key path readonly",
          "struct Grid { subscript(_ i:Int) -> String { \"ok\" }; subscript(_ s:String) -> Bool { get { true } set {} } };let result = \\Grid.[1]", "result", "any KeyPath<Grid, String> & Sendable"),
    TYPED("overloaded key path writable",
          "struct Grid { subscript(_ i:Int) -> String { \"ok\" }; subscript(_ s:String) -> Bool { get { true } set {} } };let result = \\Grid.[\"key\"]", "result", "any WritableKeyPath<Grid, Bool> & Sendable"),
    INVALID("overloaded key path rejects write",
          "struct Grid { subscript(_ i:Int) -> String { \"ok\" }; subscript(_ s:String) -> Bool { get { true } set {} } };let result:WritableKeyPath<Grid,String> = \\Grid.[1]"),
    INVALID("[T] index non-sendable",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable>(_ t:[T]) { let _: any KeyPath<Bag<[T]>,Int?> & Sendable = \\Bag<[T]>.map[t] }"),
    VALID("[T] index sendable",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable & Sendable>(_ t:[T]) { let _: any KeyPath<Bag<[T]>,Int?> & Sendable = \\Bag<[T]>.map[t] }"),
    INVALID("Set<T> index non-sendable",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable>(_ t:Set<T>) { let _: any KeyPath<Bag<Set<T>>,Int?> & Sendable = \\Bag<Set<T>>.map[t] }"),
    VALID("Set<T> index sendable",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable & Sendable>(_ t:Set<T>) { let _: any KeyPath<Bag<Set<T>>,Int?> & Sendable = \\Bag<Set<T>>.map[t] }"),
    INVALID("[T:Int] index non-sendable",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable>(_ t:[T:Int]) { let _: any KeyPath<Bag<[T:Int]>,Int?> & Sendable = \\Bag<[T:Int]>.map[t] }"),
    VALID("[T:Int] index sendable",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable & Sendable>(_ t:[T:Int]) { let _: any KeyPath<Bag<[T:Int]>,Int?> & Sendable = \\Bag<[T:Int]>.map[t] }"),
    INVALID("[Int:T] index non-sendable",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable>(_ t:[Int:T]) { let _: any KeyPath<Bag<[Int:T]>,Int?> & Sendable = \\Bag<[Int:T]>.map[t] }"),
    VALID("[Int:T] index sendable",
          "struct Bag<K:Hashable> { var map:[K:Int] };func f<T:Hashable & Sendable>(_ t:[Int:T]) { let _: any KeyPath<Bag<[Int:T]>,Int?> & Sendable = \\Bag<[Int:T]>.map[t] }"),
    INVALID("custom captured not hashable",
          "struct K {};struct Grid { subscript(_ i:K) -> Int { 0 } };let key = K();let result = \\Grid.[key]"),
    TYPED("captured enum",
          "enum K { case a,b };struct Grid { subscript(_ i:K) -> Int { 0 } };let result = \\Grid.[.a]", "result", "any KeyPath<Grid, Int> & Sendable"),
    TYPED("captured struct",
          "struct K:Hashable { let n:Int };struct Grid { subscript(_ i:K) -> Int { 0 } };let key = K(n:5);let result = \\Grid.[key]", "result", "any KeyPath<Grid, Int> & Sendable"),
    TYPED("captured public struct",
          "public struct K:Hashable { let n:Int };struct Grid { subscript(_ i:K) -> Int { 0 } };let key = K(n:5);let result = \\Grid.[key]", "result", "KeyPath<Grid, Int>"),
    TYPED("captured sendable public struct",
          "public struct K:Hashable, Sendable { let n:Int };struct Grid { subscript(_ i:K) -> Int { 0 } };let key = K(n:5);let result = \\Grid.[key]", "result", "any KeyPath<Grid, Int> & Sendable"),
    INVALID("captured unconstrained",
          "struct Grid<T> { subscript(_ i:T) -> Int { 0 } };func f<T>(_ i:T) { let _ = \\Grid<T>.[i] }"),
    VALID("captured hashable",
          "struct Grid<T> { subscript(_ i:T) -> Int { 0 } };func f<T:Hashable>(_ i:T) { let _ = \\Grid<T>.[i] }"),
    VALID("captured where",
          "struct Grid<T> { subscript(_ i:T) -> Int { 0 } };func f<T>(_ i:T) where T:Hashable, T:Sendable { let _:any KeyPath<Grid<T>,Int> & Sendable = \\Grid<T>.[i] }"),
    INVALID("captured generic hashable",
          "struct Grid<T> { subscript(_ i:T) -> Int { 0 } };func f<T:Hashable>(_ i:T) { let _:any KeyPath<Grid<T>,Int> & Sendable = \\Grid<T>.[i] }"),
    TYPED("captured frozen index",
          "@frozen public struct K:Hashable { public let n:Int };struct Grid { subscript(_ i:K) -> Int { 0 } };let key = K(n:5);let result = \\Grid.[key]", "result", "any KeyPath<Grid, Int> & Sendable"),
    TYPED("captured enum payload",
          "enum K:Hashable { case one(Int) };struct Grid { subscript(_ i:K) -> Int { 0 } };let key = K.one(5);let result = \\Grid.[key]", "result", "any KeyPath<Grid, Int> & Sendable"),
    TYPED("captured generic value",
          "struct K<T:Hashable>:Hashable { let n:T };struct Grid { subscript(_ i:K<Int>) -> Int { 0 } };let key = K(n:5);let result = \\Grid.[key]", "result", "KeyPath<Grid, Int>"),
    TYPED("captured generic sendable value",
          "struct K<T:Hashable & Sendable>:Hashable { let n:T };struct Grid { subscript(_ i:K<Int>) -> Int { 0 } };let key = K(n:5);let result = \\Grid.[key]", "result", "any KeyPath<Grid, Int> & Sendable"),
    TYPED("captured dictionary member",
          "struct K:Hashable { let n:[Int:String] };struct Grid { var entries:[K:Int] };let key = K(n:[1:\"a\"]);let result = \\Grid.entries[key]", "result", "any WritableKeyPath<Grid, Int?> & Sendable"),
};

/* Iteration tests. */
static const Case iteration_cases[] = {
    VALID("array element",
          "func f(_ xs: [Int]) { for x in xs { let _: Int = x } }"),
    INVALID("array element mismatch",
          "func f(_ xs: [Int]) { for x in xs { let _: String = x } }"),
    VALID("sliced array",
          "func f(_ xs: ArraySlice<Int>) { for x in xs { let _: Int = x } }"),
    INVALID("sliced array mismatch",
          "func f(_ xs: ArraySlice<Int>) { for x in xs { let _: Bool = x } }"),
    VALID("contiguous array",
          "func f(_ xs: ContiguousArray<Bool>) { for x in xs { let _: Bool = x } }"),
    INVALID("contiguous array mismatch",
          "func f(_ xs: ContiguousArray<Bool>) { for x in xs { let _: String = x } }"),
    VALID("dictionary entry",
          "func f(_ xs: [String: Int]) { for x in xs { let _: (key: String, value: Int) = x } }"),
    INVALID("dictionary entry mismatch",
          "func f(_ xs: [String: Int]) { for x in xs { let _: Int = x } }"),
    VALID("set member",
          "func f(_ xs: Set<Int>) { for x in xs { let _: Int = x } }"),
    INVALID("set member mismatch",
          "func f(_ xs: Set<Int>) { for x in xs { let _: Bool = x } }"),
    VALID("string characters",
          "func f(_ xs: String) { for x in xs { let _: Character = x } }"),
    INVALID("string characters mismatch",
          "func f(_ xs: String) { for x in xs { let _: Int = x } }"),
    VALID("substring characters",
          "func f(_ xs: Substring) { for x in xs { let _: Character = x } }"),
    INVALID("substring characters mismatch",
          "func f(_ xs: Substring) { for x in xs { let _: Bool = x } }"),
    VALID("integer interval",
          "func f(_ xs: Range<Int>) { for x in xs { let _: Int = x } }"),
    INVALID("integer interval mismatch",
          "func f(_ xs: Range<Int>) { for x in xs { let _: String = x } }"),
    VALID("unsigned interval",
          "func f(_ xs: ClosedRange<UInt8>) { for x in xs { let _: UInt8 = x } }"),
    INVALID("unsigned interval mismatch",
          "func f(_ xs: ClosedRange<UInt8>) { for x in xs { let _: String = x } }"),
    VALID("erased sequence",
          "func f(_ xs: AnySequence<Int>) { for x in xs { let _: Int = x } }"),
    INVALID("erased sequence mismatch",
          "func f(_ xs: AnySequence<Int>) { for x in xs { let _: Bool = x } }"),
    VALID("erased iterator",
          "func f(_ xs: AnyIterator<Bool>) { for x in xs { let _: Bool = x } }"),
    INVALID("erased iterator mismatch",
          "func f(_ xs: AnyIterator<Bool>) { for x in xs { let _: String = x } }"),
    VALID("erased collection",
          "func f(_ xs: AnyCollection<Double>) { for x in xs { let _: Double = x } }"),
    INVALID("erased collection mismatch",
          "func f(_ xs: AnyCollection<Double>) { for x in xs { let _: Bool = x } }"),
    VALID("erased two-way",
          "func f(_ xs: AnyBidirectionalCollection<Int>) { for x in xs { let _: Int = x } }"),
    INVALID("erased two-way mismatch",
          "func f(_ xs: AnyBidirectionalCollection<Int>) { for x in xs { let _: String = x } }"),
    VALID("erased random access",
          "func f(_ xs: AnyRandomAccessCollection<String>) { for x in xs { let _: String = x } }"),
    INVALID("erased random access mismatch",
          "func f(_ xs: AnyRandomAccessCollection<String>) { for x in xs { let _: Int = x } }"),
    VALID("empty collection",
          "func f(_ xs: EmptyCollection<Bool>) { for x in xs { let _: Bool = x } }"),
    INVALID("empty collection mismatch",
          "func f(_ xs: EmptyCollection<Bool>) { for x in xs { let _: String = x } }"),
    VALID("singleton",
          "func f(_ xs: CollectionOfOne<Int>) { for x in xs { let _: Int = x } }"),
    INVALID("singleton mismatch",
          "func f(_ xs: CollectionOfOne<Int>) { for x in xs { let _: Bool = x } }"),
    VALID("repeated elements",
          "func f(_ xs: Repeated<String>) { for x in xs { let _: String = x } }"),
    INVALID("repeated elements mismatch",
          "func f(_ xs: Repeated<String>) { for x in xs { let _: Int = x } }"),
    VALID("stride sequence",
          "func f(_ xs: StrideTo<Int>) { for x in xs { let _: Int = x } }"),
    INVALID("stride sequence mismatch",
          "func f(_ xs: StrideTo<Int>) { for x in xs { let _: Bool = x } }"),
    VALID("inclusive stride",
          "func f(_ xs: StrideThrough<Double>) { for x in xs { let _: Double = x } }"),
    INVALID("inclusive stride mismatch",
          "func f(_ xs: StrideThrough<Double>) { for x in xs { let _: Bool = x } }"),
    VALID("array iterator",
          "func f(_ xs: IndexingIterator<[String]>) { for x in xs { let _: String = x } }"),
    INVALID("array iterator mismatch",
          "func f(_ xs: IndexingIterator<[String]>) { for x in xs { let _: Int = x } }"),
    VALID("reversed indices",
          "func f(_ xs: ReversedCollection<Range<Int>>) { for x in xs { let _: Int = x } }"),
    INVALID("reversed indices mismatch",
          "func f(_ xs: ReversedCollection<Range<Int>>) { for x in xs { let _: Bool = x } }"),
    VALID("slice of collection",
          "func f(_ xs: Slice<[Int]>) { for x in xs { let _: Int = x } }"),
    INVALID("slice of collection mismatch",
          "func f(_ xs: Slice<[Int]>) { for x in xs { let _: Bool = x } }"),
    VALID("enumerated array",
          "func f(_ xs: EnumeratedSequence<[Bool]>) { for x in xs { let _: (offset: Int, element: Bool) = x } }"),
    INVALID("enumerated array mismatch",
          "func f(_ xs: EnumeratedSequence<[Bool]>) { for x in xs { let _: Bool = x } }"),
    VALID("zip of range and array",
          "func f(_ xs: Zip2Sequence<Range<Int>, [String]>) { for x in xs { let _: (Int, String) = x } }"),
    INVALID("zip of range and array mismatch",
          "func f(_ xs: Zip2Sequence<Range<Int>, [String]>) { for x in xs { let _: String = x } }"),
    INVALID("unconstrained input",
          "func f<S>(_ s: S) { for _ in s {} }"),
    VALID("array offset loop",
          "func f(_ a: [String]) { for i in a.indices { let _: String = a[i] } }"),
    VALID("dictionary bindings",
          "func f(_ d: [Int: String]) { for (i,v) in d where i > 0 { let _: String = v } }"),
    INVALID("dictionary key mismatch",
          "func f(_ d: [Int: String]) { for (i,v) in d { let _: String = i } }"),
    INVALID("bad tuple destructure",
          "func f(_ s: [Int]) { for (i,j) in s {} }"),
    INVALID("wrong tuple arity",
          "func f(_ s: [(Int, Bool)]) { for (i,j,k) in s {} }"),
    VALID("mutable loop binding",
          "func f(_ s: [Int]) { for var i in s { i += 1 } }"),
    INVALID("immutable loop binding",
          "func f(_ s: [Int]) { for i in s { i += 1 } }"),
    VALID("literal string loop",
          "func f() { for ch in \"abc\" { let _: Character = ch } }"),
    VALID("optional case loop",
          "func f(_ s: [Int?]) { for case let n? in s { let _: Int = n } }"),
    VALID("enum binding",
          "enum ResultTag { case done(String); case next };func f(_ s:[ResultTag]) { for case let .done(x) in s { let _: String = x } }"),
    INVALID("unsupported range bound",
          "func f(_ s: Range<Double>) { for _ in s {} }"),
    INVALID("reject scalar loop",
          "func f(_ n: Int) { for _ in n {} }"),
    INVALID("reject optional sequence",
          "func f(_ a: [String]?) { for _ in a {} }"),
    INVALID("bad where",
          "func f(_ a: [Int]) { for i in a where i {} }"),
    VALID("nested tuple where",
          "func f(_ a: [(Int, (String,Bool))]) { for (i,(s,t)) in a where t { let _: Int = i;let _: String = s } }"),
    VALID("indices and enum",
          "func f(_ a: [String]) { for (i,s) in a.enumerated() { let _: Int = i;let _: String = s } }"),
    VALID("repeat labels",
          "func f() { for s in repeatElement(true, count: 3) { let _: Bool = s } }"),
    VALID("stride by",
          "func f() { for i in stride(from: 0, to: 7, by: 2) { let _: Int = i } }"),
    VALID("inclusive stride by",
          "func f() { for i in stride(from: 2.0, through: 7.0, by: 0.5) { let _: Double = i } }"),
    VALID("zip labels",
          "func f(_ a:[String]) { for (i,s) in zip(1...3,a) { let _: Int = i; let _: String = s } }"),
    VALID("nested zip",
          "func f(_ a: [Int],_ b: String,_ c: [Double]) { for ((i,s),v) in zip(zip(a,b),c) { let _: Int = i; let _: Character = s;let _: Double = v } }"),
    INVALID("zip non-sequence",
          "func f(_ a: Int) { for _ in zip(a, [1]) {} }"),
    VALID("generic sequence",
          "func f<S: Sequence>(_ s: S) { for i in s { let _: S.Element = i } }"),
    VALID("generic where",
          "func f<S>(_ s: S) where S: Sequence, S.Element == Int { for i in s { let _: Int = i } }"),
    INVALID("generic mismatch",
          "func f<S: Sequence>(_ s:S) where S.Element == String { for i in s { let _: Bool = i } }"),
    VALID("generic pair",
          "func f<S: Sequence,T>(_ s:S,_ seed:T) where S.Element == T { for x in s { let _: T = x } }"),
    VALID("generic collection",
          "func f<S: RandomAccessCollection>(_ s: S) { for i in s { let _: S.Element = i } }"),
    VALID("primary type",
          "func f<S: Sequence<String>>(_ s:S) { for i in s { let _: String = i } }"),
    VALID("erased primary type",
          "func f(_ s: any Sequence<Int>) { for i in s { let _: Int = i } }"),
    VALID("user sequence",
          "struct Bag<T>:Sequence { let items:[T];func makeIterator() -> IndexingIterator<[T]> { items.makeIterator() } };func f(_ bag:Bag<String>) { for x in bag { let _: String = x } }"),
    VALID("user associated iterator",
          "struct Walk: Sequence, IteratorProtocol { mutating func next() -> Int? { nil } };func f(_ w:Walk) { for i in w { let _: Int = i } }"),
    INVALID("user witness mismatch",
          "struct Path: Sequence, IteratorProtocol { mutating func next() -> Int? { nil } };func f(_ path:Path) { for i in path { let _: String = i } }"),
    INVALID("unrelated nested type",
          "struct Plain { typealias Element = Int };func f(_ p:Plain) { for i in p {} }"),
    VALID("primary checks array",
          "func f<S: Sequence<Int>>(_ s: S) -> Int { 1 };let x = f([1,2])"),
    INVALID("primary rejects wrong array",
          "func f<S: Sequence<Int>>(_ s: S) -> Int { 1 };let x = f([\"no\"])"),
    VALID("primary generic witness",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x };return t };let result = f([4,5],1)"),
    VALID("primary bound where",
          "func f<S>(_ s:S) where S: Collection<Int> { for i in s { let _: Int = i } };let x = f([2])"),
    INVALID("primary bound wrong where",
          "func f<S>(_ s:S) where S: Collection<Int> { for i in s { let _: Int = i } };let x = f([\"no\"])"),
    VALID("primary associated return",
          "func f<S: Sequence<Bool>>(_ s: S) -> S.Element { true };let x:Bool = f([false])"),
    VALID("sequence enumeration",
          "func f<S: Sequence>(_ s:S) { for (i,x) in s.enumerated() { let _: Int = i;let _: S.Element = x } }"),
    VALID("nested wrappers",
          "func f(_ s:AnyRandomAccessCollection<Int>) { for (i,x) in s.reversed().enumerated() {let _: Int = x} }"),
    VALID("sequence filter and map",
          "func f(_ s:AnySequence<Int>) { for x in s.filter({ $0 > 0 }).map({ $0 + 1 }) { let _: Int = x } }"),
    VALID("array slice loop",
          "func f(_ s:[Bool]) { for x in s[0..<3] { let _: Bool = x } }"),
    VALID("zip map",
          "func f(_ a:[Int],_ b:[String]) { for x in zip(a,b).map({ $0.1 }) { let _: String = x } }"),
    INVALID("zip wrong result",
          "func f(_ a:[Int],_ b:[String]) { for x in zip(a,b).map({ $0.1 }) { let _: Int = x } }"),
    INVALID("sequence count rejected",
          "func f<S: Sequence>(_ s:S) -> Int { s.count }"),
    VALID("collection count",
          "func f<S: Collection>(_ s:S) -> Int { s.count }"),
    VALID("bidirectional last",
          "func f<S: BidirectionalCollection>(_ s:S) -> S.Element? { s.last }"),
    INVALID("sequence first rejected",
          "func f<S: Sequence>(_ s:S) -> S.Element? { s.first }"),
    VALID("repeat wrapped",
          "func f() {for (i,x) in repeatElement(true,count:3).enumerated() { let _: Bool = x } }"),
    VALID("nil filtered payload",
          "func f(_ a:[Int?]) { for case let .some(x) in a where x>1 { let _: Int = x } }"),
    VALID("slice first",
          "func f(_ a:ArraySlice<Int>) ->Int? { a.first }"),
    INVALID("known sequence element is fixed",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let a = [4,5];let result = f(a,\"no\")"),
    INVALID("fixed result rules out widening",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result: Int = f([4,5],\"no\")"),
    TYPED("boolean and integer join",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f([4,5],true)", "result", "Any"),
    TYPED("fractional element join",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f([4,5],4.5)", "result", "Double"),
    TYPED("empty literal sibling",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f([],\"no\")", "result", "String"),
    TYPED("string and integer join",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f([\"yes\"],42)", "result", "Any"),
    INVALID("explicit array cast preserved",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f([1,2] as [Int],\"no\")"),
    INVALID("contiguous cast preserved",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f([4,5] as ContiguousArray<Int>,\"no\")"),
    INVALID("interval element preserved",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f(0..<4,\"no\")"),
    TYPED("nested argument join",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f([4,5],[1])", "result", "Any"),
    TYPED("optional element join",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f([4,5],nil)", "result", "Int?"),
    TYPED("heterogeneous element join",
          "func f<S: Sequence<U>,U>(_ s:S, _ t:U) -> U { for x in s { return x }; return t };let result = f([1, \"a\"],3)", "result", "Any"),
    TYPED("projected literal widens",
          "func echo<S: Sequence>(_ s: S, _ x: S.Element) -> S.Element { x };let result = echo([1, 2], \"oops\")", "result", "Any"),
    INVALID("projected value is fixed",
          "func echo<S: Sequence>(_ s: S, _ x: S.Element) -> S.Element { x };let values = [1, 2];let bad = echo(values, \"oops\")"),
    TYPED("projected numeric join",
          "func echo<S: Sequence>(_ s: S, _ x: S.Element) -> S.Element { x };let result = echo([1, 2], 2.5)", "result", "Double"),
};

/* Put the requirement on the last protocol so finding the member is independent
 * of finding the inherited class bound. */
#define REFINEMENTS \
    "protocol P1: P0 {}\nprotocol P2: P1 {}\nprotocol P3: P2 {}\n" \
    "protocol P4: P3 {}\nprotocol P5: P4 {}\nprotocol P6: P5 {}\n" \
    "protocol P7: P6 {}\nprotocol P8: P7 {}\n" \
    "protocol End: P8 { var n: Int { get set } }\n"
#define OBJECT_REFINEMENTS "protocol P0: AnyObject {}\n" REFINEMENTS
#define SHADOWED_ACTOR "protocol Actor {}\nprotocol End: Actor { var n: Int { get set } }\n"

static const Case reference_cases[] = {
    VALID("deep class requirement through existential",
        OBJECT_REFINEMENTS "func set(_ p: any End) { p.n = 1 }"),
    INVALID("deep unconstrained requirement",
        "protocol P0 {}\n" REFINEMENTS "func set<T: End>(_ p: T) { p.n = 1 }"),
    INVALID("immutable tuple containing a reference",
        OBJECT_REFINEMENTS "func replace<T: End>(_ p: (T, Int), _ other: T) { p.0 = other }"),
    INVALID("source protocol shadows actor protocol",
        SHADOWED_ACTOR "func set<T: End>(_ p: T) { p.n = 1 }"),
    VALID("mutable receiver of shadowing protocol",
        SHADOWED_ACTOR "func set<T: End>(_ p: inout T) { p.n = 1 }"),
    VALID("source protocol with a class restriction",
        "protocol Actor: AnyObject {}\nprotocol End: Actor { var n: Int { get set } }\n"
        "func set<T: End>(_ p: T) { p.n = 1 }"),
    INVALID("subscript through source protocol",
        "protocol Actor {}\nprotocol End: Actor { subscript(_ i: Int) -> Int { get set } }\n"
        "func set(_ p: any End) { p[0] = 1 }"),
    INVALID("source protocol shadows a class constraint",
        "protocol AnyObject {}\nprotocol End: AnyObject { var n: Int { get set } }\n"
        "func set<T: End>(_ p: T) { p.n = 1 }"),
    VALID("actor restriction on a protocol",
        "protocol End: Actor { nonisolated var n: Int { get set } }\n"
        "func set<T: End>(_ p: T) { p.n = 1 }"),
    VALID("class restriction with a nonmutating setter",
        "protocol Value { var n: Int { get nonmutating set } }\nprotocol End: AnyObject, Value {}\n"
        "func set<T: End>(_ p: T) { p.n = 1 }"),
    INVALID("cyclic refinement",
        "protocol Left: Right { var n: Int { get set } }\nprotocol Right: Left {}\n"
        "func set(_ p: any Left) { p.n = 1 }")
};

/* Queries tests. */
enum { Q_FLOW, Q_MAYBE, Q_UNSET, Q_CALL, Q_LOOP, Q_CHAIN, Q_OPTIONAL, Q_MEMBER,
       Q_LOCAL, Q_STATIC, Q_REFERENCE, Q_VALUE, Q_INHERITED };

static const Case query_cases[] = {
    [Q_FLOW] = VALID("query flow",
        "func f(_ flag:Bool) -> Int { let value:Int; "
        "if flag { value = 1 } else { value = 2 };return value }"),
    [Q_MAYBE] = INVALID("query conditional read",
        "func f(_ flag:Bool) -> Int { let value:Int; if flag { value = 1 };return value }"),
    [Q_UNSET] = INVALID("query uninitialized read",
        "func f() -> Int { let value:Int;return value }"),
    [Q_CALL] = VALID("query substitutions",
        "func combine<A,B>(_ a:A, other:B, offset:Int = 0, transform:(A,B)->B) -> B "
        "{ transform(a,other) };let name = combine(1,other:\"one\") { n,s in s }"),
    [Q_LOOP] = VALID("query loop",
        "func f(_ d:[String:Int]) { for (k,v) in d { let other = v } }"),
    [Q_CHAIN] = VALID("query implicit base",
        "struct Tag { static var zero:Tag { Tag() };func add(_ x:Int)->Tag { self } };"
        "let mark:Tag = .zero.add(2)"),
    [Q_OPTIONAL] = VALID("query optional",
        "enum Tone { case low }; let a: Tone? = .low;let b: Tone? = .none"),
    [Q_MEMBER] = VALID("query fields",
        "struct Record { let n:Int; var label:String };let a = 3,b = true"),
    [Q_LOCAL] = VALID("query nested declaration",
        "func outer() -> Int { func inner(_ n: Int) -> Int { n + 1 }; return inner(4) }"),
    [Q_STATIC] = VALID("query inferred static initializer",
        "func make(_ f: (Int) -> Int) -> Int { f(3) };"
        "struct Record { static let value = make { $0 + 1 } }"),
    [Q_REFERENCE] = VALID("write through reference in a tuple",
        OBJECT_REFINEMENTS "func set<T>(_ p: (T, Int)) where T: End { p.0.n = 1 }"),
    [Q_VALUE] = INVALID("write through value in a tuple",
        SHADOWED_ACTOR "func set<T: End>(_ p: (T, Int)) { p.0.n = 1 }"),
    [Q_INHERITED] = INVALID("class restriction does not change inherited setter",
        "protocol Value { var n: Int { get set } }\nprotocol End: AnyObject, Value {}\n"
        "func set<T: End>(_ p: (T, Int)) { p.0.n = 1 }")
};

static unsigned checks, failures;

#define QUERY(test) do { \
    if (!(test)) { \
        fprintf(stderr, "%s:%d failed query %s\n", __FILE__, __LINE__, #test); \
        ++failures; \
        return; \
    } \
} while (0)

static bool is_type(const TcContext *ctx, const TcType *ty, const char *name) {
    char text[128];
    if (!ty) return false;
    tc_format_type(ctx, ty, text, sizeof(text));
    return !strcmp(text, name);
}

static void query_solution(const Case *c, const SourceFile *file, TcContext *ctx) {
    const AstDecl *first = file->decls[0];
    if (c == &query_cases[Q_FLOW] || c == &query_cases[Q_MAYBE] || c == &query_cases[Q_UNSET]) {
        QUERY(first->kind == DECL_FUNC && first->as.func_decl.body_count >= 2);
        AstStmt *const *body = first->as.func_decl.body;
        const AstStmt *ret = body[first->as.func_decl.body_count - 1];
        QUERY(body[0]->kind == STMT_DECL && ret->kind == STMT_RETURN);
        QUERY(is_type(ctx, tc_binding_type(ctx, body[0]->as.decl, 0), "Int"));
        QUERY(!tc_binding_type(ctx, body[0]->as.decl, 1));
        TcInitState state = c == &query_cases[Q_FLOW] ? TC_INIT_INITIALIZED :
                            c == &query_cases[Q_MAYBE] ? TC_INIT_MAYBE : TC_INIT_UNINITIALIZED;
        QUERY(tc_init_state(ctx, ret->as.expr) == state);
        if (state != TC_INIT_UNINITIALIZED) {
            QUERY(body[1]->kind == STMT_IF && body[1]->as.if_stmt.then_count == 1);
            const AstStmt *assign = body[1]->as.if_stmt.then_body[0];
            QUERY(assign->kind == STMT_EXPR && assign->as.expr->kind == EXPR_ASSIGN);
            QUERY(tc_init_state(ctx, assign->as.expr->as.op_expr.lhs) == TC_INIT_UNINITIALIZED);
        }
    } else if (c == &query_cases[Q_REFERENCE] || c == &query_cases[Q_VALUE] || c == &query_cases[Q_INHERITED]) {
        const AstDecl *fn = file->decls[file->decl_count - 1u];
        QUERY(fn->kind == DECL_FUNC && fn->as.func_decl.body_count == 1);
        const AstStmt *stmt = fn->as.func_decl.body[0];
        QUERY(stmt->kind == STMT_EXPR && stmt->as.expr->kind == EXPR_ASSIGN);
        const AstExpr *lhs = stmt->as.expr->as.op_expr.lhs;
        QUERY(lhs->kind == EXPR_MEMBER && lhs->as.member.base->kind == EXPR_MEMBER);
        tc_find_facts(ctx, &file, 1);
        TcStorageUse property = tc_expr_storage(ctx, lhs);
        TcStorageUse element = tc_expr_storage(ctx, lhs->as.member.base);
        QUERY(property.lvalue_known && property.is_lvalue == (c == &query_cases[Q_REFERENCE]));
        QUERY(element.lvalue_known && !element.is_lvalue);
        if (c == &query_cases[Q_REFERENCE]) {
            QUERY(property.access == TC_ACCESS_WRITE && property.base == TC_ACCESS_READ);
            QUERY(element.access == TC_ACCESS_READ);
        }
    } else if (c == &query_cases[Q_CALL]) {
        QUERY(file->decl_count == 2 && file->decls[1]->kind == DECL_LET);
        const AstExpr *expr = file->decls[1]->as.var_decl.bindings[0].init;
        const TcCallResolution *call = tc_resolved_call(ctx, expr);
        QUERY(call && call->argument_count == 3 && call->parameter_count == 4);
        QUERY(tc_resolved_overload(ctx, expr) == first);
        QUERY(call->argument_to_parameter[2] == 3);
        QUERY(is_type(ctx, tc_call_argument_type(ctx, expr, 0), "Int"));
        QUERY(is_type(ctx, tc_call_argument_type(ctx, expr, 1), "String"));
        QUERY(is_type(ctx, tc_call_parameter_type(ctx, expr, 2), "Int"));
        TcType *closure = tc_call_argument_type(ctx, expr, 2);
        QUERY(closure && closure->kind == TC_TY_FUNC && closure->as.func.param_count == 2);
        QUERY(is_type(ctx, closure->as.func.ret, "String"));
        QUERY(expr->kind == EXPR_CALL && expr->as.call.trailer_count == 1);
        const AstExpr *body = expr->as.call.trailers[0].closure;
        TcType *inferred = tc_inferred_closure(ctx, body);
        QUERY(inferred && inferred->kind == TC_TY_FUNC && inferred->as.func.param_count == 2);
        QUERY(is_type(ctx, inferred->as.func.params[0].type, "Int"));
        QUERY(is_type(ctx, inferred->as.func.params[1].type, "String"));
        QUERY(is_type(ctx, inferred->as.func.ret, "String"));
        QUERY(tc_inferred_closure(ctx, body) == inferred && !tc_inferred_closure(ctx, expr));
        QUERY(!tc_call_argument_type(ctx, expr, 3) && !tc_call_parameter_type(ctx, expr, 4));
        uint32_t n = 0;
        const TcGenericBinding *bindings = tc_generic_substitutions(ctx, expr, &n);
        QUERY(n == 2 && bindings && sv_eq_cstr(bindings[0].name, "A"));
        QUERY(sv_eq_cstr(bindings[1].name, "B") && is_type(ctx, bindings[1].type, "String"));
        QUERY(!tc_implicit_member_base(ctx, expr));
        QUERY(tc_diag_count(ctx) == 0 && tc_resolved_call(ctx, expr) == call);
    } else if (c == &query_cases[Q_LOOP]) {
        QUERY(first->kind == DECL_FUNC && first->as.func_decl.body_count == 1);
        const AstStmt *loop = first->as.func_decl.body[0];
        QUERY(loop->kind == STMT_FOR_IN);
        const AstPattern *pat = loop->as.for_in.pattern;
        QUERY(pat->kind == PAT_TUPLE && pat->as.tuple.elem_count == 2);
        TcType *element = tc_for_in_element_type(ctx, loop);
        QUERY(element && element->kind == TC_TY_TUPLE && tc_pattern_type(ctx, pat) == element);
        QUERY(is_type(ctx, tc_pattern_type(ctx, pat->as.tuple.elems[0].pat), "String"));
        QUERY(is_type(ctx, tc_pattern_type(ctx, pat->as.tuple.elems[1].pat), "Int"));
        QUERY(!tc_for_in_element_type(ctx, loop->as.for_in.body[0]));
    } else if (c == &query_cases[Q_CHAIN]) {
        QUERY(file->decl_count == 2 && file->decls[1]->kind == DECL_LET);
        const AstExpr *expr = file->decls[1]->as.var_decl.bindings[0].init;
        QUERY(expr->kind == EXPR_CALL && expr->as.call.callee->kind == EXPR_MEMBER);
        const AstExpr *root = expr->as.call.callee->as.member.base;
        QUERY(is_type(ctx, tc_implicit_member_base(ctx, expr), "Tag"));
        QUERY(tc_implicit_member_base(ctx, root) == tc_implicit_member_base(ctx, expr));
    } else if (c == &query_cases[Q_OPTIONAL]) {
        QUERY(file->decl_count == 3);
        const AstExpr *a = file->decls[1]->as.var_decl.bindings[0].init;
        const AstExpr *b = file->decls[2]->as.var_decl.bindings[0].init;
        QUERY(is_type(ctx, tc_implicit_member_base(ctx, a), "Tone"));
        QUERY(is_type(ctx, tc_implicit_member_base(ctx, b), "Tone?"));
    } else if (c == &query_cases[Q_MEMBER]) {
        QUERY(file->decl_count == 2 && first->kind == DECL_STRUCT);
        QUERY(first->as.type_decl.member_count == 2);
        QUERY(is_type(ctx, tc_binding_type(ctx, first->as.type_decl.members[0], 0), "Int"));
        QUERY(is_type(ctx, tc_binding_type(ctx, first->as.type_decl.members[1], 0), "String"));
        QUERY(is_type(ctx, tc_binding_type(ctx, file->decls[1], 0), "Int"));
        QUERY(is_type(ctx, tc_binding_type(ctx, file->decls[1], 1), "Bool"));
        QUERY(!tc_binding_type(ctx, first, 0) && !tc_pattern_type(ctx, NULL));
        QUERY(!tc_for_in_element_type(NULL, NULL) && !tc_call_argument_type(NULL, NULL, 0));
        QUERY(!tc_implicit_member_base(ctx, NULL) && tc_init_state(ctx, NULL) == TC_INIT_UNKNOWN);
    } else if (c == &query_cases[Q_LOCAL]) {
        QUERY(first->kind == DECL_FUNC && first->as.func_decl.body_count == 2);
        AstStmt *const *body = first->as.func_decl.body;
        QUERY(body[0]->kind == STMT_DECL && body[0]->as.decl->kind == DECL_FUNC);
        QUERY(body[1]->kind == STMT_RETURN && body[1]->as.expr->kind == EXPR_CALL);
        const AstExpr *call = body[1]->as.expr;
        QUERY(tc_resolved_overload(ctx, call) == body[0]->as.decl);
        QUERY(is_type(ctx, tc_call_argument_type(ctx, call, 0), "Int"));
    } else if (c == &query_cases[Q_STATIC]) {
        QUERY(file->decl_count == 2 && file->decls[1]->kind == DECL_STRUCT);
        QUERY(file->decls[1]->as.type_decl.member_count == 1);
        const AstDecl *field = file->decls[1]->as.type_decl.members[0];
        QUERY(field->kind == DECL_LET && field->as.var_decl.binding_count == 1);
        const AstExpr *call = field->as.var_decl.bindings[0].init;
        QUERY(call && call->kind == EXPR_CALL && call->as.call.trailer_count == 1);
        QUERY(is_type(ctx, tc_binding_type(ctx, field, 0), "Int"));
        QUERY(is_type(ctx, tc_expr_type(ctx, call), "Int"));
        QUERY(tc_resolved_overload(ctx, call) == first);
        TcType *inferred = tc_inferred_closure(ctx, call->as.call.trailers[0].closure);
        QUERY(inferred && inferred->kind == TC_TY_FUNC && inferred->as.func.param_count == 1);
        QUERY(is_type(ctx, inferred->as.func.params[0].type, "Int"));
        QUERY(is_type(ctx, inferred->as.func.ret, "Int"));
    }
}

/* Driver tests. */
static void run_case(const Case *c) {
    ++checks;
    Arena arena;
    arena_init(&arena, 65536);
    ParseResult parse = {0};
    SourceFile *file = parse_source_file(&arena, c->source, (uint32_t)strlen(c->source), &parse);
    if (!file || !parse.ok) {
        fprintf(stderr, "%s failed to parse at %u:%u (%s)\n", c->name,
                parse.first_error.loc.line, parse.first_error.loc.col,
                parse.first_error.msg ? parse.first_error.msg : "unknown");
        ++failures;
    } else {
        TcContext *ctx = tc_create(NULL);
        TcResult result = {0};
        bool ok = tc_check_file(ctx, file, &result);
        if (ok != c->valid || result.ok != ok || (result.error_count == 0) != ok) {
            fprintf(stderr, "%s expected %s\n", c->name, c->valid ? "success" : "failure");
            tc_print_diags(ctx, stderr);
            ++failures;
        } else if (c->global) {
            char actual[256] = "<missing>";
            TcType *type = tc_lookup_global_type(ctx, c->global);
            if (type) tc_format_type(ctx, type, actual, sizeof(actual));
            if (strcmp(actual, c->type)) {
                fprintf(stderr, "%s expected %s for %s, got %s\n",
                        c->name, c->type, c->global, actual);
                ++failures;
            }
        }
        query_solution(c, file, ctx);
        tc_destroy(ctx);
    }
    arena_free(&arena);
}

typedef struct {
    const Case *cases;
    size_t count;
} Suite;

#define SUITE(a) {a, sizeof(a) / sizeof((a)[0])}

/* Compile with arena, ast, lexer, parser, typecheck, rapidmod, sdk_swift
 * and sdk_swift_v2. Run --emit-cases in an empty directory to reproduce
 * the independent Swift compiler checks. */
int main(int argc, char **argv) {
    static const Suite suites[] = {
        SUITE(init_cases), SUITE(generic_cases), SUITE(context_cases),
        SUITE(iteration_cases), SUITE(reference_cases), SUITE(query_cases)
    };
    bool emit = argc == 2 && !strcmp(argv[1], "--emit-cases");
    if (argc != 1 && !emit) return 2;
    unsigned index = 0;
    for (size_t s = 0; s < sizeof(suites) / sizeof(suites[0]); ++s) {
        for (size_t i = 0; i < suites[s].count; ++i) {
            const Case *c = &suites[s].cases[i];
            if (emit) {
                char filename[64];
                snprintf(filename, sizeof(filename), "case_%04u_%s.swift",
                         index, c->valid ? "valid" : "invalid");
                FILE *f = fopen(filename, "wx");
                if (!f || fputs(c->source, f) < 0 || fputc('\n', f) == EOF || fclose(f)) return 2;
                printf("%s %s\t%s\t%s\n", filename, c->name,
                       c->global ? c->global : "-", c->type ? c->type : "-");
            } else run_case(c);
            ++index;
        }
    }
    if (emit) return 0;
    printf("%u source cases, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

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

/* Return cases. */
static const Case return_cases[] = {
    VALID("optional priority fallback",
          "func choose(_ p: TaskPriority?) async -> TaskPriority { return p ?? .medium }"),
    VALID("priority if let",
          "func choose(_ p: TaskPriority?) async -> TaskPriority { if let p { return p }; return .medium }"),
    VALID("priority guard",
          "func choose(_ p: TaskPriority?) -> TaskPriority { guard let p else { return .low }; return p }"),
    VALID("priority default",
          "func choose(_ p: TaskPriority? = nil) async -> TaskPriority { p ?? .high }"),
    VALID("priority explicit",
          "func choose(_ p: TaskPriority?) async -> TaskPriority { return p ?? TaskPriority.medium }"),
    INVALID("invalid priority",
          "func choose(_ p: TaskPriority?) async -> TaskPriority { return p }"),
    VALID("local enum fallback",
          "enum Priority { case high, low }; func choose(_ p: Priority?) async -> Priority { p ?? .high }"),
    VALID("local enum guard",
          "enum Priority { case high, low }; func choose(_ p: Priority?) -> Priority { guard let p else { return .low }; return p }"),
    VALID("optional coalescing nested",
          "func f(_ n: Int?\?) -> Int? { n ?? 0 }"),
    INVALID("invalid optional coalescing",
          "func f(_ n: Int?\?) -> Int { n ?? 0 }"),
    VALID("unwrap after two",
          "func f(_ n: Int?\?) -> Int { (n ?? nil) ?? 0 }"),
    VALID("optional ternary",
          "func f(_ flag: Bool) -> UInt8? { flag ? 255 : nil }"),
    VALID("implicit if optional",
          "func f(_ flag: Bool) -> UInt8? { if flag { 255 } else { nil } }"),
    VALID("explicit if optional",
          "func f(_ flag: Bool) -> UInt8? { return if flag { 255 } else { nil } }"),
    VALID("optional reduction",
          "func f(_ a: UInt8?, _ b: UInt8?) -> UInt8 { a ?? b ?? 0 }"),
    VALID("coalescing nested pair",
          "func f(_ a: UInt8?, _ b: UInt8?) -> UInt8? { a ?? b }"),
    VALID("implicit optional case",
          "func f() -> UInt8? { .some(255) }"),
    INVALID("literal too large",
          "func f() -> UInt8? { 256 }"),
    INVALID("literal unsigned negative",
          "func f() -> UInt8 { -1 }"),
    VALID("optional signed minimum",
          "func f() -> Int8? { -128 }"),
    INVALID("typed local stays Int",
          "func f() -> UInt8 { let x = 12; return x }"),
    INVALID("optional typed local stays Int",
          "func f() -> UInt8? { let x = 12; return x }"),
    VALID("forced value",
          "func f(_ x: UInt8?) -> UInt8 { return x! }"),
    VALID("alias if let",
          "typealias Value = Int?; func f(_ x: Value) -> Int { if let x { return x }; return 0 }"),
    VALID("alias guard let",
          "typealias Value = Int?; func f(_ x: Value) -> Int { guard let x else { return 0 }; return x }"),
    VALID("enum default member",
          "enum Priority { case high, low }; func choose(_ p: Priority? = .low) -> Priority { if let p { return p }; return .high }"),
    VALID("void tuple return",
          "func f() -> () { return }"),
    VALID("void named return",
          "func f() -> Void { return () }"),
    VALID("void init",
          "func f() -> Void { return Void() }"),
    VALID("empty tuple alias",
          "typealias Unit = (); func f() -> Unit {}"),
    TYPED("void cast",
          "let f = () as Void", "f", "Void"),
    TYPED("unit function empty",
          "let a: () -> () = {}; let v = a()", "v", "Void"),
    TYPED("function consumes void",
          "func f(_ x: ()) -> Int { 7 }; let a = f(())", "a", "Int"),
    INVALID("function missing void",
          "func f(_ x: ()) -> Int { 7 }; let a = f()"),
    INVALID("zero arity extra unit",
          "func f() -> Int { 7 }; let a = f(())"),
    INVALID("invalid void explicit return",
          "func f() -> Void { return 1 }"),
    INVALID("invalid zero explicit return",
          "func f() -> () { return 1 }"),
    TYPED("generic unit",
          "func id<T>(_ x: T) -> T { x }; let v = id(())", "v", "Void"),
    VALID("optional void",
          "func unit(_ flag: Bool) -> ()? { if flag { return () }; return nil }"),
    VALID("optional void closure call",
          "func run(_ f: (() -> Void)?) -> Void? { f?() }"),
    INVALID("optional call unwrapped",
          "func run(_ f: (() -> Void)?) -> Void { return f?() }"),
    TYPED("tuple function",
          "func run<T>(_ f: () -> T) -> T { f() }; let v = run {}", "v", "Void"),
    TYPED("unit closure",
          "func run<T>(_ f: () -> T) -> T { f() }; let v = run { () }", "v", "Void"),
    TYPED("generic void result function",
          "func call<T>(_ f: () -> T) -> T { f() }; func g() {}; let v = call(g)", "v", "Void"),
    VALID("void optional fallback",
          "func unit(_ f: (() -> Void)?) -> Void { return f?() ?? () }"),
    VALID("priority switch shorthand",
          "func choose(_ p: TaskPriority?) -> TaskPriority { switch p { case let value?: return value; case nil: return .low } }"),
    VALID("priority switch some",
          "func choose(_ p: TaskPriority?) -> TaskPriority { switch p { case .some(let value): return value; case .none: return .low } }"),
    VALID("priority switch expression",
          "func choose(_ p: TaskPriority?) -> TaskPriority { switch p { case .some(let value): value; case .none: .low } }"),
    VALID("priority if case",
          "func choose(_ p: TaskPriority?) -> TaskPriority { if case .some(let v) = p { return v }; return .medium }"),
    VALID("priority guard case",
          "func choose(_ p: TaskPriority?) -> TaskPriority { guard case let v? = p else { return .medium }; return v }"),
    VALID("priority async identity",
          "func choose(_ p: TaskPriority?, fallback: TaskPriority) async -> TaskPriority { if let p { return p }; return fallback }"),
    VALID("priority async shadow",
          "func choose(_ p: TaskPriority?, fallback: TaskPriority) async -> TaskPriority { guard let p else { return fallback }; return p }"),
    VALID("priority static",
          "struct Factory { static func choose(_ p: TaskPriority?) -> TaskPriority { p ?? .background } }"),
    VALID("priority local wrapper",
          "func minimum(_ p: TaskPriority?) -> TaskPriority { p ?? .utility }; func choose(_ p: TaskPriority?) async -> TaskPriority { minimum(p) }"),
    VALID("priority property",
          "struct Factory { let p: TaskPriority?; var selected: TaskPriority { if let p { return p }; return .low } }"),
    TYPED("priority inferred",
          "let p = TaskPriority.high", "p", "TaskPriority"),
    TYPED("priority user",
          "let p = TaskPriority.userInitiated", "p", "TaskPriority"),
    TYPED("priority interactive",
          "let p = TaskPriority.userInteractive", "p", "TaskPriority"),
    TYPED("priority default prop",
          "let p = TaskPriority.default", "p", "TaskPriority"),
    TYPED("priority raw",
          "let p = TaskPriority(rawValue: 1); let x = p.rawValue", "x", "UInt8"),
    INVALID("priority literal own",
          "let p: TaskPriority = 3"),
    VALID("priority compare",
          "func f(_ a: TaskPriority, _ b: TaskPriority) -> Bool { a < b }"),
    INVALID("priority hash",
          "func f<T: Hashable>(_ n: T) {}; f(TaskPriority.high)"),
    VALID("priority coding",
          "func f<T: Codable>(_ n: T) {}; f(TaskPriority.high)"),
    VALID("priority send",
          "func f<T: Sendable>(_ n: T) {}; f(TaskPriority.high)"),
    INVALID("priority empty init",
          "let p = TaskPriority()"),
    VALID("zero unsigned",
          "func f() -> UInt8 { -0 }"),
    INVALID("unary unsigned",
          "func f(_ x: UInt8) -> UInt8 { -x }"),
    INVALID("paren unsigned",
          "func f() -> UInt8 { -(1) }"),
    INVALID("int exceed",
          "let n = 9223372036854775808"),
    TYPED("boundary",
          "let n = -9223372036854775808", "n", "Int"),
    TYPED("exceed Swift UInt",
          "let n: UInt64 = 0xffff_ffff_ffff_ffff", "n", "UInt64"),
    INVALID("invalid unsigned lowest",
          "let n: UInt8? = -1"),
    INVALID("mixed local literal int",
          "func f() -> Double { let y = 1; return 2.0 * y }"),
    TYPED("empty unit call",
          "func run<T>(_ f: () -> T) -> T { f() }; let v = run({})", "v", "Void"),
    VALID("nil unit closure",
          "func call(_ f: (() -> Void)?) { f?() }"),
    INVALID("invalid extra unit",
          "func f(_ h: () -> Void) { h(()) }"),
    INVALID("value to unit closure",
          "func f() -> Int { 1 }; let h: () -> Void = f"),
    TYPED("implicit unit discard",
          "let h: () -> Void = { 1 }; let z = h()", "z", "Void"),
    INVALID("explicit unit discard",
          "let h: () -> Void = { return 1 }"),
    TYPED("no unit argument",
          "func g<T>(_ f: (T) -> T, _ v: T) -> T { f(v) }; let u = g({$0}, ())", "u", "Void"),
    INVALID("nonoptional unwrap rejected",
          "func f(_ p: TaskPriority) -> TaskPriority { if let p { return p }; return .medium }"),
    INVALID("guard else retains optional",
          "func f(_ p: TaskPriority?) -> TaskPriority { guard let p else { return p }; return p }"),
    INVALID("narrow only one layer",
          "func f(_ p: TaskPriority?\?) -> TaskPriority { if let p { return p }; return .high }"),
    VALID("twice via guard",
          "func f(_ p: TaskPriority?\?) -> TaskPriority { guard let p, let p else { return .high }; return p }"),
    VALID("priority exhaustive bool",
          "func f(_ p: TaskPriority?, _ b: Bool) -> TaskPriority { switch b { case true: p ?? .low; case false: .high } }"),
    VALID("optional guard filter",
          "func f(_ p: TaskPriority?) -> TaskPriority { guard let p, p > .low else { return .medium }; return p }"),
    INVALID("guarded switch nonexhaustive",
          "func f(_ p: TaskPriority?) -> TaskPriority { switch p { case .some(let v) where v > .low: return v; case nil: return .low } }"),
    VALID("switch with guard and fallback",
          "func f(_ p: TaskPriority?) -> TaskPriority { switch p { case let v? where v > .low: v; default: .low } }"),
    VALID("wrapped case static",
          "struct V { var value: TaskPriority?; func min() -> TaskPriority { if let value = self.value { return value }; return .low } }"),
    VALID("optional chaining member",
          "struct V { var value: TaskPriority? }; func f(_ x: V?) -> TaskPriority { return x?.value ?? .background }"),
    VALID("optional chaining closure member",
          "struct V { let act: (() -> UInt8)? }; func f(_ x: V) -> UInt8 { x.act?() ?? 0 }"),
    INVALID("if with nil fail",
          "func f(_ b: Bool) -> TaskPriority { if b { .medium } else { nil } }"),
    VALID("static property guard",
          "struct Wrapper { static let p: TaskPriority? = nil; static var chosen: TaskPriority { guard let p else { return .medium }; return p } }"),
    VALID("shadow global in guard",
          "let p: Int = 5; struct Wrapper { let p: TaskPriority?; func f() -> TaskPriority { guard let p else { return .low }; return p } }"),
    VALID("local declaration shadows priority",
          "struct TaskPriority { let token: Int }; func f(_ p: TaskPriority?) -> TaskPriority { p ?? TaskPriority(token: 1) }"),
    INVALID("unknown priority member",
          "func f(_ p: TaskPriority?) -> TaskPriority { p ?? .missing }"),
    INVALID("priority constructor wrong raw",
          "func f() -> TaskPriority { .init(rawValue: -1) }"),
    VALID("optional switch explicit",
          "func f(_ p: TaskPriority?) -> TaskPriority { return switch p { case let v?: v; default: .medium } }"),
    VALID("right nested nil",
          "func f(_ x: UInt8?\?) -> UInt8 { (x ?? .none) ?? 255 }"),
    VALID("nil chains",
          "func f(_ x: UInt8??, _ y: UInt8?) -> UInt8 { (x ?? y) ?? 255 }"),
    VALID("factory fallback",
          "func f(_ p: TaskPriority?, fallback: () -> TaskPriority?) -> TaskPriority { p ?? fallback() ?? .high }"),
    VALID("factory inferred value",
          "func f(_ p: TaskPriority?) -> TaskPriority { let value = p ?? .high; return value }"),
    VALID("generic factory selection",
          "func picker<T>(_ left: T?, _ right: T) -> T { left ?? right }; func f(_ p: TaskPriority?) -> TaskPriority { picker(p, .low) }"),
    VALID("async fallback awaited",
          "func get() async -> TaskPriority? { nil }; func f() async -> TaskPriority { (await get()) ?? .medium }"),
    VALID("async factory optional try",
          "func get() async throws -> TaskPriority? { nil }; func f() async -> TaskPriority { (try? await get()) ?? .medium }"),
    VALID("typed unit alias",
          "typealias Unit = Void; func f() -> Unit { return }"),
    VALID("alias initialized unit",
          "typealias Unit = Void; func f() -> Unit { Unit() }"),
    VALID("optional function result",
          "func f(_ h: (() -> UInt8?)?) -> UInt8? { h?() }"),
    VALID("nested optional invocation",
          "func f(_ h: (() -> UInt8?)?) -> UInt8 { h?() ?? 7 }"),
    INVALID("wrong arity optional invocation",
          "func f(_ h: ((Int) -> UInt8)?) -> UInt8? { h?() }"),
    VALID("optional unit argument",
          "func f(_ h: ((()) -> UInt8)?) -> UInt8? { h?(()) }"),
    INVALID("nil instead of void",
          "func f() -> Void { return nil }"),
    INVALID("optional bare return fails",
          "func f() -> Void? { return }"),
    VALID("unit tuple return from function",
          "func a() {}; func f() -> () { return a() }"),
    TYPED("unit optional fallback",
          "let f: (() -> Void)? = nil; let v = f?() ?? ()", "v", "Void"),
    TYPED("unit optional call tag",
          "let f: (() -> Void)? = nil; let v = f?()", "v", "Void?"),
    TYPED("void generic closure inference",
          "func get<T>(_ f: () -> T) -> [T] { [f()] }; let v = get {}", "v", "[Void]"),
    TYPED("empty closure with arguments",
          "func get<T>(_ x: Int, _ f: () -> T) -> T { f() }; let v = get(0) {}", "v", "Void"),
    INVALID("zero args to unit param fails",
          "func f(_ h: (()) -> Void) { h() }"),
    VALID("empty tuple to unit param",
          "func f(_ h: (()) -> Void) { h(()) }"),
    TYPED("tuple unit array",
          "let v = [(), Void()]", "v", "[Void]"),
    TYPED("optional literal nil typed",
          "let n: Int?? = 4; let v = n ?? nil", "v", "Int?"),
    INVALID("generic call local stays Int",
          "func id<T>(_ x: T) -> T { x }; func f() -> UInt8 { let v = id(255); return v }"),
    INVALID("tuple local stays Int",
          "func f() -> UInt8 { let t = (1,2); return t.0 }"),
    INVALID("array local stays Int",
          "func f() -> UInt8 { let a = [1,2]; return a[0] }"),
    INVALID("typed unsigned invalid array",
          "func f() -> [UInt8] { [0, 1, -1] }"),
    INVALID("typed unsigned invalid nested",
          "func f() -> (UInt8, Int8?) { (-1, 0) }"),
    INVALID("too negative signed minimum",
          "func f() -> Int8 { -129 }"),
    INVALID("negative plus overflow",
          "func f() -> UInt8 { return 256 }"),
    INVALID("global inferred overflow",
          "let huge = 18446744073709551616"),
    VALID("typed hex signed minimum",
          "func f() -> Int8? { -0x80 }"),
    INVALID("optional short branch",
          "func f(_ b: Bool) -> UInt8 { if b { 0 } else { 256 } }"),
    VALID("optional conditional lift",
          "func f(_ b: Bool) -> Int? { b ? 1 : nil }"),
    INVALID("wrong switch result",
          "func f(_ n: UInt8?) -> UInt8 { return switch n { case let x?: x; case nil: \"zero\" } }"),
    VALID("switch priority value",
          "func f(_ n: TaskPriority?) -> TaskPriority { return switch n { case let x?: x; case nil: .low } }"),
    INVALID("switch mismatched shorthand",
          "func f(_ n: TaskPriority?) -> TaskPriority { return switch n { case let x?: x; case nil: .absent } }"),
    TYPED("switch yield inference",
          "let n: UInt8? = 1; let v = switch n { case .some(let x): x; default: UInt8(0) }", "v", "UInt8"),
    TYPED("switch yield default integer",
          "let n: UInt8? = nil; let v = switch n { case .some: 3; case .none: 4 }", "v", "Int"),
    INVALID("switch nonexhaustive no value",
          "func f(_ x: UInt8?) -> UInt8 { return switch x { case let n?: n } }"),
    INVALID("switch multi-statement branch fail",
          "func f(_ x: Int?) -> Int { return switch x { case .some(let x): x; default: let v = 1; v } }"),
    INVALID("return local nil",
          "func f() -> Int? { let n = nil; return n }"),
    INVALID("typed local empty array",
          "func f() -> [Int] { let a = []; return a }"),
    INVALID("typed local empty dictionary",
          "func f() -> [Int: Bool] { let d = [:]; return d }"),
    INVALID("implicit closure variable should retain Int",
          "func f() -> UInt8 { let a = { 4 }; return a() }"),
    INVALID("implicit property should retain Int",
          "struct Test { let a = 4; var b: UInt8 { a } }"),
    TYPED("typed unit named",
          "typealias Unit = Void; let a = Unit()", "a", "Void"),
    INVALID("raw overflow extra member",
          "struct Test { let a = 9223372036854775808 }"),
    TYPED("optional generic function",
          "func unwrap<T>(_ f: (() -> T)?, _ value: T) -> T { f?() ?? value }; let result = unwrap(nil, ())", "result", "Void"),
    INVALID("expected void function mismatch",
          "func foo() -> Int { 1 }; func use(_ f: () -> Void) {}; use(foo)"),
    VALID("void explicit empty parens",
          "func f(_ callback: () -> Void) { return callback() }"),
    TYPED("unit raw value",
          "let n = Void()", "n", "Void"),
    VALID("nested priority default symbol",
          "func f(_ p: TaskPriority?) -> TaskPriority { p ?? .userInitiated }"),
};

/* Numeric cases. */
static const Case numeric_cases[] = {
    TYPED("graphics subtraction",
          "import Foundation\nlet g: CGFloat = 12\nlet value = g - 1", "value", "CGFloat"),
    TYPED("graphics literal difference",
          "import Foundation\nlet g: CGFloat = 12\nlet value = 1 - g", "value", "CGFloat"),
    TYPED("graphics sum",
          "import Foundation\nlet g: CGFloat = 12\nlet value = g + 2", "value", "CGFloat"),
    TYPED("graphics literal sum",
          "import Foundation\nlet g: CGFloat = 12\nlet value = 3 + g", "value", "CGFloat"),
    TYPED("graphics product",
          "import Foundation\nlet g: CGFloat = 12\nlet value = g * 4", "value", "CGFloat"),
    TYPED("graphics literal product",
          "import Foundation\nlet g: CGFloat = 12\nlet value = 5 * g", "value", "CGFloat"),
    TYPED("graphics quotient",
          "import Foundation\nlet g: CGFloat = 12\nlet value = g / 6", "value", "CGFloat"),
    TYPED("graphics literal quotient",
          "import Foundation\nlet g: CGFloat = 12\nlet value = 7 / g", "value", "CGFloat"),
    TYPED("graphics negative operand",
          "import Foundation\nlet g: CGFloat = 12\nlet value = g + (-9)", "value", "CGFloat"),
    TYPED("graphics nested literal",
          "import Foundation\nlet g: CGFloat = 12\nlet value = g - (2 * 3)", "value", "CGFloat"),
    TYPED("graphics nested typed left",
          "import Foundation\nlet g: CGFloat = 12\nlet value = (g - 2) * (3 + 4)", "value", "CGFloat"),
    TYPED("graphics nested typed right",
          "import Foundation\nlet g: CGFloat = 12\nlet value = (1 / 2) + (g * 3)", "value", "CGFloat"),
    TYPED("graphics two anchored terms",
          "import Foundation\nlet g: CGFloat = 12\nlet value = (g * 2) + (3 * g)", "value", "CGFloat"),
    TYPED("graphics fraction grouping",
          "import Foundation\nlet g: CGFloat = 12\nlet value = (0.5 + 2) * (g - 3)", "value", "CGFloat"),
    TYPED("graphics conditional term",
          "import Foundation\nlet g: CGFloat = 12\nlet value = (g * 2) + (true ? 3 : 1)", "value", "CGFloat"),
    TYPED("graphics literal decimal",
          "import Foundation\nlet g: CGFloat = 12\nlet value = g - 2.5", "value", "CGFloat"),
    TYPED("double subtraction",
          "let d: Double = 12\nlet value = d - 1", "value", "Double"),
    TYPED("double literal subtraction",
          "let d: Double = 12\nlet value = 1 - d", "value", "Double"),
    TYPED("double nested left",
          "let d: Double = 12\nlet value = (d + 2) * (1 / 2)", "value", "Double"),
    TYPED("double nested right",
          "let d: Double = 12\nlet value = (2 + 3) / (d - 4)", "value", "Double"),
    TYPED("double decimal mixed",
          "let d: Double = 12\nlet value = (2 + 3) / (d - 1.25)", "value", "Double"),
    TYPED("double staged nested",
          "let d: Double = 12\nlet value = ((1 + 2) * (3 + 4)) / ((d - 2) + 1)", "value", "Double"),
    TYPED("mixed graphics and double",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g + d", "value", "Double"),
    TYPED("double and graphics",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = d * g", "value", "Double"),
    TYPED("graphics compared with double",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = d <= g", "value", "Bool"),
    TYPED("outer product fixes graphics",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g * (d + 3)", "value", "CGFloat"),
    TYPED("anchored sum times nested term",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = (g - 1) * (d + 3)", "value", "CGFloat"),
    TYPED("typed right difference binds first",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g * (d - 3)", "value", "Double"),
    TYPED("outer quotient binds first",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g / (d - 3)", "value", "CGFloat"),
    TYPED("left grouped denominator",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = (d + 3) / g", "value", "CGFloat"),
    TYPED("reversed grouped product",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = (d + 3) * g", "value", "Double"),
    TYPED("reversed literal fixes double",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g * (3 + d)", "value", "Double"),
    TYPED("decimal fixes double",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g * (d + 3.0)", "value", "Double"),
    TYPED("explicit double conversion",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g * (Double(3) + 2)", "value", "Double"),
    TYPED("explicit double cast",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g * ((d as Double) + 2)", "value", "Double"),
    TYPED("two concrete double arguments",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g + (d + d)", "value", "Double"),
    TYPED("typed mixed literal grouping",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g + (d + (2 * 3))", "value", "CGFloat"),
    TYPED("conditional grouped on right",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = g + (true ? d : 1)", "value", "CGFloat"),
    TYPED("conditional grouped on left",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = (true ? d : 1) * g", "value", "CGFloat"),
    TYPED("double expression normal order",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = (d * 3) / (g + 1)", "value", "Double"),
    TYPED("double expression narrow divisor",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet value = (d * 3) / (g - 1)", "value", "CGFloat"),
    INVALID("concrete integer in mixed arithmetic",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet i: Int = 3\nlet value = g * (d + i)"),
    INVALID("nested typed integer incompatible",
          "import Foundation\nlet g: CGFloat = 12\nlet d: Double = 12\nlet i: Int = 3\nlet value = g * (i + 3)"),
    TYPED("nested decimal tree",
          "let value = (1 + 2) * (1.5 + 2)", "value", "Double"),
    TYPED("decimal sibling right",
          "let value = (1 + 2) * 1.5", "value", "Double"),
    TYPED("decimal sibling left",
          "let value = 1.5 * (1 + 2)", "value", "Double"),
    TYPED("integer default arithmetic",
          "let value = (1 + 2) / 2", "value", "Int"),
    TYPED("float nested",
          "let f: Float = 9; let value = (f - 2) * (3 - 1)", "value", "Float"),
    TYPED("comparison anchored left",
          "import Foundation\nlet g: CGFloat = 12\nlet value = (g - 1) > (1 + 2)", "value", "Bool"),
    TYPED("equality anchored right",
          "import Foundation\nlet g: CGFloat = 12\nlet value = (1 + 2) == (g - 1)", "value", "Bool"),
    TYPED("shift result context",
          "let n: UInt8 = 1; let value = 2 << n", "value", "Int"),
    TYPED("widened shift count",
          "let n: UInt8 = 1; let value = n << 512", "value", "UInt8"),
    TYPED("cross width relational",
          "let a: UInt8 = 2; let b: Int = 6; let value = a < b", "value", "Bool"),
    TYPED("cross width equality",
          "let a: UInt8 = 2; let b: Int = 6; let value = b == a", "value", "Bool"),
    TYPED("byte upper bound",
          "let hi: UInt8 = 200; let value = 0...hi", "value", "ClosedRange<UInt8>"),
    TYPED("byte lower bound",
          "let lo: UInt8 = 1; let value = lo..<100", "value", "Range<UInt8>"),
    TYPED("two byte bounds",
          "let lo: UInt8 = 1; let hi: UInt8 = 2; let value = lo...hi", "value", "ClosedRange<UInt8>"),
    TYPED("byte digits closed",
          "let value = UInt8(ascii: \"0\")...UInt8(ascii: \"9\")", "value", "ClosedRange<UInt8>"),
    TYPED("byte digits half open",
          "let value = UInt8(ascii: \"0\")..<UInt8(ascii: \":\")", "value", "Range<UInt8>"),
    TYPED("nested byte range",
          "let lo: UInt8 = 1; let value = (lo + 2)..<(5 * 6)", "value", "Range<UInt8>"),
    TYPED("nested graphics range",
          "import Foundation\nlet g: CGFloat = 12\nlet value = (1 + 2)...(g - 1)", "value", "ClosedRange<CGFloat>"),
    TYPED("nested double range",
          "let d: Double = 12\nlet value = (d - 1)..<(10 + 2)", "value", "Range<Double>"),
    TYPED("float literal range",
          "let value = (1 + 2)...(4.5 + 2)", "value", "ClosedRange<Double>"),
    TYPED("typed integer nested",
          "let u: UInt16 = 2; let value = (1 + 2) * (u + 3)", "value", "UInt16"),
    TYPED("byte range match",
          "let p: UInt8 = 6; let value = (1...9) ~= p", "value", "Bool"),
    TYPED("compound denominator",
          "import Foundation\nlet g: CGFloat = 12\nlet value = (g - 3) / (2 * (3 + (4 - 1)))", "value", "CGFloat"),
    VALID("graphics compound",
          "import Foundation\nfunc work(_ g: inout CGFloat) { g -= 1; g += 2; g *= 3; g /= 4 }"),
    VALID("graphics nested compound",
          "import Foundation\nfunc work(_ g: inout CGFloat) { g -= (2 * 3); g += (1 + 3) * (4 - 1); g *= (true ? 2 : 3) }"),
    VALID("double compound",
          "func work(_ d: inout Double) { d -= 1; d *= 3; d /= 4; d += 5 }"),
    VALID("mixed floating compounds",
          "import Foundation\nfunc work(_ d: inout Double, _ g: inout CGFloat) { d += g; g *= d }"),
    VALID("byte compound",
          "func work(_ b: inout UInt8) { b += 2; b %= 5; b &= 3; b |= 4; b ^= 1 }"),
    VALID("shift mixed compound",
          "func work(_ b: inout UInt8, _ n: Int) { b <<= n; b >>= 500 }"),
    VALID("digits static closed range",
          "struct Digits { static var digits: ClosedRange<UInt8> { UInt8(ascii: \"0\")...UInt8(ascii: \"9\") } }"),
    VALID("digits static open range",
          "struct Digits { static var digits: Range<UInt8> { UInt8(ascii: \"0\")..<UInt8(ascii: \":\") } }"),
    VALID("byte closed endpoints",
          "let x: ClosedRange<UInt8> = 0...255"),
    VALID("byte open endpoints",
          "let x: Range<UInt8> = 4..<200"),
    VALID("nested byte bounds",
          "let x: ClosedRange<UInt8> = (1 + 2)...(5 * 6)"),
    VALID("negative signed endpoints",
          "let x: Range<Int8> = -128..<127"),
    VALID("signed short bounds",
          "let x: ClosedRange<Int16> = -32768...32767"),
    VALID("short unsigned bound",
          "let x: Range<UInt16> = 0..<65535"),
    VALID("wide unsigned bound",
          "let x: Range<UInt32> = 0..<90000"),
    VALID("unsigned max bound",
          "let x: ClosedRange<UInt64> = 0...18446744073709551615"),
    VALID("optional byte range",
          "let x: Range<UInt8>? = 0..<10"),
    VALID("optional double sum",
          "let x: Double? = 2 * (1 + 2)"),
    VALID("byte argument context",
          "func use(_ x: ClosedRange<UInt8>) {}\nuse(0...255)"),
    VALID("byte return context",
          "func bounds() -> Range<UInt8> { 1..<15 }"),
    VALID("byte alias range",
          "typealias Byte = UInt8\nlet x: ClosedRange<Byte> = 0...255"),
    VALID("byte range assignment",
          "func work(_ data: inout Range<UInt8>) { data = 3..<10 }"),
    INVALID("typed integer and graphics",
          "import Foundation\nlet g: CGFloat = 12\nlet i: Int = 2; let x = g - i"),
    INVALID("integer variable before graphics",
          "import Foundation\nlet g: CGFloat = 12\nlet i: Int = 2; let x = i * g"),
    INVALID("inferred integer before graphics",
          "import Foundation\nlet g: CGFloat = 12\nlet i = 2; let x = i * g"),
    INVALID("integer variable after double",
          "let d: Double = 12\nlet i: Int = 2; let x = d / i"),
    INVALID("integer term after graphics",
          "import Foundation\nlet g: CGFloat = 12\nlet i: Int = 2; let x = (g + 1) / (i - 1)"),
    INVALID("float with graphics",
          "import Foundation\nlet g: CGFloat = 12\nlet f: Float = 2; let x = f * g"),
    INVALID("noninteger bitwise",
          "import Foundation\nlet g: CGFloat = 12\nlet x = g & 1"),
    INVALID("floating remainder",
          "let d: Double = 12\nlet x = d % 2"),
    INVALID("typed integer in graphics compound",
          "import Foundation\nfunc work(_ g: inout CGFloat, _ i: Int) { g -= i }"),
    INVALID("typed integer in double compound",
          "func work(_ d: inout Double, _ i: Int) { d += i }"),
    INVALID("typed byte mismatch",
          "func work(_ b: inout UInt8, _ i: Int) { b *= i }"),
    INVALID("mixed-width modulo",
          "func work(_ b: inout UInt8, _ i: Int) { b %= i }"),
    INVALID("mixed-width bitwise",
          "func work(_ b: inout UInt8, _ i: Int) { b &= i }"),
    INVALID("mixed-width wrapping",
          "func work(_ b: inout UInt8, _ i: Int) { b &+= i }"),
    INVALID("byte compound overflow",
          "func work(_ b: inout UInt8) { b |= 256 }"),
    INVALID("floating modulo compound",
          "func work(_ d: inout Double) { d %= 5 }"),
    INVALID("mismatched range kinds",
          "let x: Range<UInt8> = 1...2"),
    INVALID("uint overflow endpoint",
          "let x: ClosedRange<UInt8> = 0...256"),
    INVALID("uint negative endpoint",
          "let x: Range<UInt8> = -1..<4"),
    INVALID("signed overflow endpoint",
          "let x: Range<Int8> = -129..<4"),
    INVALID("mixed bound widths",
          "let lo: UInt8 = 1; let hi: UInt16 = 100; let x = lo...hi"),
    INVALID("integer typed endpoint",
          "let hi: Int = 4; let x: Range<UInt8> = 0..<hi"),
    INVALID("fractional byte endpoint",
          "let x: ClosedRange<UInt8> = 0...1.5"),
    INVALID("byte match typed int",
          "let i: Int = 1; let r: Range<UInt8> = 0..<4; let x = r ~= i"),
    INVALID("graphics shift compound",
          "import Foundation\nfunc work(_ g: inout CGFloat) { g <<= 2 }"),
    INVALID("byte addition overflow",
          "let b: UInt8 = 2; let x = b + 256"),
    INVALID("byte overflow as nested operand",
          "let b: UInt8 = 2; let x = b + (3 + 256)"),
    INVALID("negative byte as nested operand",
          "let b: UInt8 = 2; let x = b + (-1)"),
    VALID("signed minimum in expression",
          "func f(_ n: Int8) -> Int8 { n + (-128) }"),
    INVALID("typed Float is not Double",
          "let a: Float = 1; let b: Double = 2; let value = (a - 1) + (b + 3)"),
    INVALID("integer compound operand",
          "func f(_ b: inout UInt8, _ i: Int) { b += (i + 1) }"),
    TYPED("operator with nested literal result",
          "struct Scale { static func * (s: Scale, x: Double) -> Scale { s } }\nlet value = Scale() * (2 + 3)", "value", "Scale"),
    TYPED("operator with typed left operand",
          "struct Scale { static func * (x: Double, s: Scale) -> Scale { s } }\nlet value = (2 + 3) * Scale()", "value", "Scale"),
    INVALID("operator cannot convert typed variable",
          "struct Scale { static func * (s: Scale, x: Double) -> Scale { s } }\nlet i: Int = 3; let value = Scale() * i"),
    VALID("generic shift target",
          "let n: UInt8 = 2; let x: UInt16 = 1 << n"),
    VALID("range byte implicit members",
          "let x: ClosedRange<UInt8> = .min ... .max"),
    VALID("range negative signed literal",
          "let x: ClosedRange<Int8> = -128...127"),
    INVALID("negative unsigned compound",
          "func f(_ x: inout UInt8) { x += -1 }"),
    VALID("optional numeric context",
          "let u: UInt8? = (2 + 3) * (4 - 1)"),
    INVALID("overflowing hexadecimal endpoint",
          "let x: Range<UInt8> = 0..<0x100"),
    INVALID("typed integer binding repeated",
          "func f(_ g: Double) -> Double { let v = 2; return g - v }"),
    TYPED("repeated nested denominator",
          "let d: Double = 1\nlet value = (d - 1) * (1 + (2 + (3 + (4 + (5 + (6 + (7 + 8)))))))", "value", "Double"),
};

/* Projection cases. */
static const Case projection_cases[] = {
    TYPED("generic owner and inferred result",
        "struct Lookup<T> { let value:T; subscript(index:Int) -> T { value } }\n"
        "let answer = Lookup(value: \"item\")[0]",
        "answer", "String"),
    INVALID("single index label is implicit",
        "struct Grid { subscript(index:Int) -> Bool { true } }\n"
        "let answer = Grid()[index: 0]"),
    TYPED("two identical label spellings",
        "struct Grid { subscript(index index:Int) -> Int { index } }\n"
        "let answer = Grid()[index: 3]",
        "answer", "Int"),
    INVALID("two labels out of order",
        "struct Grid { subscript(row r:Int, col c:Int) -> Int { r+c } }\n"
        "let answer = Grid()[col: 3, row: 4]"),
    TYPED("generic subscript returns index",
        "struct Echo { subscript<T>(value:T) -> T { value } }\n"
        "let answer = Echo()[\"a\"]",
        "answer", "String"),
    VALID("generic subscript result context",
        "struct Reader { subscript<T>(key:String) -> T { fatalError() } }\n"
        "func fetch(_ reader:Reader) -> [UInt8] { reader[\"bytes\"] }"),
    INVALID("unbound generic subscript",
        "struct Reader { subscript<T>(key:String) -> T { fatalError() } }\n"
        "let answer = Reader()[\"bytes\"]"),
    TYPED("subscript same type",
        "struct Store<T> { subscript<S:Sequence>(seq:S) -> S.Element? where S.Element == T { nil } }\n"
        "let answer = Store<Int>()[[1, 2]]",
        "answer", "Int?"),
    INVALID("subscript same type mismatch",
        "struct Store<T> { subscript<S:Sequence>(seq:S) -> S.Element? where S.Element == T { nil } }\n"
        "let answer = Store<Int>()[[\"a\"]]"),
    INVALID("read-only generic subscript write",
        "struct Box<T> { var value:T; subscript(index:Int) -> T { value } }\n"
        "func replace(_ box:inout Box<Int>) { box[0] = 1 }"),
    VALID("inout generic subscript write",
        "struct Box<T> { var value:T; subscript(index:Int) -> T { get { value } set { value = newValue } } }\n"
        "func replace<T>(_ box:inout Box<T>, _ x:T) { box[0] = x }"),
    INVALID("immutable generic subscript write",
        "struct Box<T> { var value:T; subscript(index:Int) -> T { get { value } set { value = newValue } } }\n"
        "func replace<T>(_ box:Box<T>, _ x:T) { box[0] = x }"),
    VALID("class subscript write",
        "final class Grid { subscript(index:Int) -> Int { get { index } set {} } }\n"
        "func replace(_ grid:Grid) { grid[0] = 2 }"),
    VALID("write through nonmutating setter",
        "struct Grid { subscript(index:Int) -> Int { get { index } nonmutating set {} } }\n"
        "func replace(_ grid:Grid) { grid[0] = 2 }"),
    TYPED("declared keyPath label",
        "struct Lookup { subscript<T>(keyPath key:T) -> T { key } }\n"
        "let answer = Lookup()[keyPath: \"item\"]",
        "answer", "String"),
    TYPED("universal keyPath alongside unrelated subscript",
        "struct Lookup { let n:Int; subscript(index:Int) -> String { \"\" } }\n"
        "let answer = Lookup(n: 2)[keyPath: \\.n]",
        "answer", "Int"),
    TYPED("collection dependent index",
        "func entry<C:Collection>(_ c:C, _ i:C.Index) -> C.Element { c[i] }\n"
        "let answer = entry([\"a\"], 0)",
        "answer", "String"),
    TYPED("collection index before receiver",
        "func entry<C:Collection>(_ i:C.Index, _ c:C) -> C.Element { c[i] }\n"
        "let answer = entry(0, [true])",
        "answer", "Bool"),
    INVALID("no arbitrary integer collection index",
        "func entry<C:Collection>(_ c:C) -> C.Element { c[0] }"),
    TYPED("same-type collection index",
        "func entry<C:Collection>(_ c:C) -> C.Element where C.Index == Int { c[0] }\n"
        "let answer = entry([1])",
        "answer", "Int"),
    TYPED("start index of generic collection",
        "func first<C:Collection>(_ c:C) -> C.Element { c[c.startIndex] }\n"
        "let answer = first([\"a\"])",
        "answer", "String"),
    TYPED("collection with primary associated type",
        "func first<C:Collection<Int>>(_ c:C) -> Int { c[c.startIndex] }\n"
        "let answer = first([1])",
        "answer", "Int"),
    INVALID("sequence does not promise subscripting",
        "func entry<S:Sequence>(_ s:S) -> S.Element { s[0] }"),
    INVALID("read-only collection write",
        "func replace<C:Collection>(_ c:inout C, _ i:C.Index, _ x:C.Element) { c[i] = x }"),
    VALID("mutable collection write",
        "func replace<C:MutableCollection>(_ c:inout C, _ i:C.Index, _ x:C.Element) { c[i] = x }\n"
        "var ints = [0]; replace(&ints, 0, 3)"),
    INVALID("mutable collection with immutable binding",
        "func replace<C:MutableCollection>(_ c:C, _ i:C.Index, _ x:C.Element) { c[i] = x }"),
    TYPED("collection range result",
        "func part<C:Collection>(_ c:C, _ bounds:Range<C.Index>) -> C.SubSequence { c[bounds] }\n"
        "let answer = part([1, 2], 0..<1)",
        "answer", "ArraySlice<Int>"),
    TYPED("array slice subscript",
        "let answer = [\"a\", \"b\"][0...1][1]",
        "answer", "String"),
    INVALID("array slice mismatched index",
        "let answer = [\"a\", \"b\"][0...1][false]"),
    VALID("array slice write",
        "func replace(_ a:inout ArraySlice<Int>) { a[a.startIndex] = 0 }"),
    TYPED("index after projected slice",
        "func head<C:Collection>(_ c:C) -> C.Element { c[c.startIndex] }\n"
        "let answer = head([1, 2][0..<1])",
        "answer", "Int"),
    TYPED("dictionary optional element",
        "func item<K:Hashable,T>(_ d:[K:T?], _ key:K) -> T?? { d[key] }\n"
        "let d: [Int:String?] = [0: nil]; let answer = item(d, 0)",
        "answer", "String??"),
    TYPED("bare generic root inferred from index",
        "struct Echo<T> { subscript(index:T) -> T { index } }\n"
        "let answer = \\Echo.[1]",
        "answer", "any KeyPath<Echo<Int>, Int> & Sendable"),
    TYPED("bare generic root inferred from context",
        "struct Box<T> { var item:T }\n"
        "let answer: KeyPath<Box<String>, String> = \\Box.item",
        "answer", "KeyPath<Box<String>, String>"),
    INVALID("missing generic root binding",
        "struct Box<T> { var item:T }\n"
        "let answer = \\Box.item"),
    TYPED("key path generic subscript",
        "struct Echo { subscript<T:Hashable>(value:T) -> T { value } }\n"
        "let answer = \\Echo.[\"abc\"]",
        "answer", "any KeyPath<Echo, String> & Sendable"),
    TYPED("key path dependent result",
        "struct Items<C:Collection> { var item:C.Element }\n"
        "let answer = \\Items<[Bool]>.item",
        "answer", "any WritableKeyPath<Items<[Bool]>, Bool> & Sendable"),
    TYPED("key path constrained subscript",
        "struct Items<C:Collection> { subscript(i:C.Index) -> C.Element { fatalError() } }\n"
        "let answer = \\Items<[Bool]>.[0]",
        "answer", "any KeyPath<Items<[Bool]>, Bool> & Sendable"),
    TYPED("key path variable result from context",
        "struct Reader { subscript<T>(key:String) -> T { fatalError() } }\n"
        "let answer: KeyPath<Reader, Int> = \\.[\"count\"]",
        "answer", "KeyPath<Reader, Int>"),
    VALID("key path result overload from context",
        "struct Grid { subscript(i:Int) -> Bool { true }; subscript(i:Int) -> String { \"\" } }\n"
        "func read(_ g:Grid) -> String { g[keyPath: \\.[1]] }"),
    TYPED("key path multi-index",
        "struct Grid { subscript(x:Int, y:String) -> String { y } }\n"
        "let answer = \\Grid.[1, \"name\"]",
        "answer", "any KeyPath<Grid, String> & Sendable"),
    TYPED("key path two labels",
        "struct Grid { subscript(row r:Int, col c:Int) -> Int { get { r + c } set {} } }\n"
        "let answer = \\Grid.[row: 2, col: 3]",
        "answer", "any WritableKeyPath<Grid, Int> & Sendable"),
    INVALID("key path wrong label",
        "struct Grid { subscript(row r:Int) -> Bool { true } }\n"
        "let answer = \\Grid.[col: 1]"),
    INVALID("key path two labels wrong type",
        "struct Grid { subscript(row r:Int, col c:Int) -> Int { r+c } }\n"
        "let answer = \\Grid.[row: 2, col: \"c\"]"),
    TYPED("key path defaulted capture",
        "struct Grid { subscript(row r:Int, col c:Int = 0) -> Int { r+c } }\n"
        "let answer = \\Grid.[row: 2]",
        "answer", "any KeyPath<Grid, Int> & Sendable"),
    INVALID("key path nonhashable omitted default",
        "struct Tag {}; struct Grid { subscript(i:Int, t:Tag = Tag()) -> Bool { true } }\n"
        "let answer = \\Grid.[1]"),
    INVALID("key path nonhashable second capture",
        "struct Tag {}; struct Grid { subscript(i:Int, t:Tag) -> Bool { true } }\n"
        "let answer = \\Grid.[1, Tag()]"),
    INVALID("key path tuple capture",
        "struct Grid { subscript(pair:(Int,Int)) -> Bool { true } }\n"
        "let answer = \\Grid.[(1, 2)]"),
    TYPED("key path second capture loses sendability",
        "public struct Tag:Hashable {}; struct Grid { subscript(i:Int, t:Tag) -> Bool { true } }\n"
        "let answer = \\Grid.[1, Tag()]",
        "answer", "KeyPath<Grid, Bool>"),
    TYPED("key path reference reset",
        "final class Grid { subscript(i:Int) -> Int { get { i } set {} } }\n"
        "struct Root { let grid:Grid }; let answer = \\Root.grid[0]",
        "answer", "any ReferenceWritableKeyPath<Root, Int> & Sendable"),
    TYPED("key path nonmutating setter",
        "struct Grid { subscript(i:Int) -> Int { get { i } nonmutating set {} } }\n"
        "let answer = \\Grid.[1]",
        "answer", "any ReferenceWritableKeyPath<Grid, Int> & Sendable"),
    TYPED("key path identity on class",
        "final class Grid {}; let answer = \\Grid.self",
        "answer", "any WritableKeyPath<Grid, Grid> & Sendable"),
    INVALID("key path erased reference setter",
        "final class Grid { var n:Int = 0 }\n"
        "func write(_ g:Grid, _ p:WritableKeyPath<Grid, Int>) { g[keyPath:p] = 2 }"),
    VALID("key path explicit reference setter",
        "final class Grid { var n:Int = 0 }\n"
        "func write(_ g:Grid, _ p:ReferenceWritableKeyPath<Grid, Int>) { g[keyPath:p] = 2 }"),
    INVALID("key path invariant optional value",
        "struct Item { let n:Int }\n"
        "let answer: KeyPath<Item, Int?> = \\.n"),
    INVALID("key path invariant erased value",
        "struct Item { let n:Int }\n"
        "let answer: KeyPath<Item, Any> = \\.n"),
    TYPED("key path before root argument",
        "struct Item { let n:Int }\n"
        "func read<R,T>(_ p:KeyPath<R,T>, _ r:R) -> T { r[keyPath:p] }\n"
        "let answer = read(\\.n, Item(n: 3))",
        "answer", "Int"),
    VALID("key path mutable collection index",
        "func path<C:MutableCollection>(_ i:C.Index) -> WritableKeyPath<C,C.Element> where C.Index:Hashable { \\.[i] }"),
    VALID("key path read-only collection index",
        "func path<C:Collection>(_ i:C.Index) -> KeyPath<C,C.Element> where C.Index:Hashable { \\.[i] }"),
    INVALID("key path collection missing hashability",
        "func path<C:Collection>(_ i:C.Index) -> KeyPath<C,C.Element> { \\.[i] }"),
    INVALID("key path collection missing mutability",
        "func path<C:Collection>(_ i:C.Index) -> WritableKeyPath<C,C.Element> where C.Index:Hashable { \\.[i] }"),
    TYPED("key path array range",
        "struct Bag { var values:[String] }\n"
        "let answer = \\Bag.values[0..<2]",
        "answer", "any WritableKeyPath<Bag, ArraySlice<String>> & Sendable"),
    TYPED("key path array slice element",
        "struct Bag { var values:[Int] }\n"
        "let answer = \\Bag.values[0...1][0]",
        "answer", "any WritableKeyPath<Bag, Int> & Sendable"),
    TYPED("key path array index expression",
        "struct Bag { var values:[String] }\n"
        "let answer = \\Bag.values[1 + 1]",
        "answer", "any WritableKeyPath<Bag, String> & Sendable"),
    INVALID("key path array invalid compound",
        "struct Bag { var values:[String] }\n"
        "let answer = \\Bag.values[\"ab\" + \"cd\"]"),
    TYPED("key path array nested index",
        "struct Bag { var values:[Bool] }\n"
        "let indexes = [1, 0]; let answer = \\Bag.values[indexes[0]]",
        "answer", "any WritableKeyPath<Bag, Bool> & Sendable"),
    INVALID("key path array invalid nested type",
        "struct Bag { var values:[Bool] }\n"
        "let indexes = [\"a\"]; let answer = \\Bag.values[indexes[0]]"),
    INVALID("key path dictionary default autoclosure",
        "struct Bag { var values:[String:Int] }\n"
        "let answer = \\Bag.values[\"key\", default: 0]"),
    TYPED("key path dictionary escaped bracket",
        "struct Bag { var values:[String:Int] }\n"
        "let answer = \\Bag.values[\"[x], ]\"]",
        "answer", "any WritableKeyPath<Bag, Int?> & Sendable"),
    TYPED("key path collection startIndex",
        "struct Bag { var values:[Bool] }\n"
        "let answer = \\Bag.values.startIndex",
        "answer", "any KeyPath<Bag, Int> & Sendable"),
    TYPED("string index projection",
        "let s = \"abc\"; let answer = s.startIndex",
        "answer", "String.Index"),
    TYPED("string positional subscript",
        "func get<C:Collection>(_ c:C, _ i:C.Index) -> C.Element { c[i] }\n"
        "let s = \"abc\"; let answer = get(s, s.startIndex)",
        "answer", "Character"),
    TYPED("string literal position",
        "let s = \"abc\"; let answer = \"abc\"[s.startIndex]",
        "answer", "Character"),
    INVALID("string opaque index mismatch",
        "func get(_ s:String) -> Character { s[0] }"),
    INVALID("string immutable element",
        "func set(_ s:inout String, _ x:Character) { s[s.startIndex] = x }"),
    TYPED("string position range",
        "let s = \"abc\"; let answer = s[s.startIndex..<s.endIndex]",
        "answer", "Substring"),
    VALID("string position aliases",
        "func index(_ i:Substring.Index) -> String.Index { i }"),
    TYPED("string position key path",
        "let s = \"abc\"; let answer = \\String.[s.startIndex]",
        "answer", "any KeyPath<String, Character> & Sendable"),
    TYPED("generic collection range uses comparable index",
        "func part<C:Collection>(_ c:C, _ i:C.Index, _ j:C.Index) -> C.SubSequence { c[i..<j] }\n"
        "let s = \"abc\"; let answer = part(s, s.startIndex, s.endIndex)",
        "answer", "Substring"),
    TYPED("typed slice from literal",
        "let answer: ArraySlice<UInt8> = [1, 2, 3][0..<2]",
        "answer", "ArraySlice<UInt8>"),
    TYPED("dictionary projection in generic context",
        "func identity<T>(_ t:T) -> T { t }\n"
        "let answer = identity([\"a\": 2][\"a\"])",
        "answer", "Int?"),
    INVALID("missing identity root binding",
        "struct G<T> { let x:T }; let answer = \\G.self"),
    TYPED("typed identity root",
        "struct G<T> { let x:T }; let answer = \\G<Int>.self",
        "answer", "any WritableKeyPath<G<Int>, G<Int>> & Sendable"),
    TYPED("optional key path projection map",
        "struct Grid { subscript(i:Int) -> String { \"\" } }; struct Root { let grid:Grid? }\n"
        "let list: [Root] = []; let answer = list.map(\\.grid?[0])",
        "answer", "[String?]"),
    TYPED("associated subscript witnesses",
        "protocol Lookup { associatedtype Key; associatedtype Value; subscript(k:Key) -> Value { get } }\n"
        "struct Store:Lookup { subscript(k:String) -> Int { k.count } }\n"
        "func fetch<L:Lookup>(_ l:L, _ k:L.Key) -> L.Value { l[k] }\n"
        "let answer = fetch(Store(), \"abc\")",
        "answer", "Int"),
    VALID("associated key path getter",
        "protocol Lookup { associatedtype Key:Hashable; associatedtype Value; subscript(k:Key) -> Value { get } }\n"
        "func path<L:Lookup>(_ key:L.Key) -> KeyPath<L,L.Value> { \\.[key] }"),
    VALID("associated key path setter",
        "protocol Lookup { associatedtype Key:Hashable; associatedtype Value; subscript(k:Key) -> Value { get set } }\n"
        "func path<L:Lookup>(_ key:L.Key) -> WritableKeyPath<L,L.Value> { \\.[key] }"),
    INVALID("associated key path get only",
        "protocol Lookup { associatedtype Key:Hashable; associatedtype Value; subscript(k:Key) -> Value { get } }\n"
        "func path<L:Lookup>(_ key:L.Key) -> WritableKeyPath<L,L.Value> { \\.[key] }"),
    TYPED("key path constrained extension",
        "struct G<T> {}; extension G where T == Int { subscript(i:T) -> String { \"\" } }\n"
        "let answer = \\G<Int>.[1]",
        "answer", "any KeyPath<G<Int>, String> & Sendable"),
    INVALID("key path excludes unavailable extension",
        "struct G<T> {}; extension G where T == Int { subscript(i:T) -> String { \"\" } }\n"
        "let answer = \\G<String>.[\"a\"]"),
    INVALID("key path throwing getter",
        "struct G { subscript(i:Int) -> String { get throws { \"\" } } }\n"
        "let answer = \\G.[1]"),
    INVALID("key path mutating getter",
        "struct G { subscript(i:Int) -> String { mutating get { \"\" } } }\n"
        "let answer = \\G.[1]"),
    INVALID("key path async getter",
        "struct G { subscript(i:Int) -> String { get async { \"\" } } }\n"
        "let answer = \\G.[1]"),
    INVALID("wrong key path root",
        "struct A { var n:Int }; struct B { var n:Int }\n"
        "func read(_ a:A, _ p:KeyPath<B, Int>) -> Int { a[keyPath:p] }"),
    VALID("erased key path result",
        "struct A { var n:Int }\n"
        "func read(_ a:A, _ p:AnyKeyPath) -> Any? { a[keyPath:p] }"),
    VALID("partial key path result",
        "struct A { var n:Int }\n"
        "func read(_ a:A, _ p:PartialKeyPath<A>) -> Any { a[keyPath:p] }"),
    VALID("collection wrapper position",
        "func read(_ a:CollectionOfOne<String>) -> String { a[0] }"),
    TYPED("key path delimiter in comment",
        "struct R { var a:[Int] }; let answer = \\R.a[1 /* ] */]",
        "answer", "any WritableKeyPath<R, Int> & Sendable"),
    TYPED("nonmutating computed property in path",
        "struct Grid { var item:Int { get {1} nonmutating set {} } }\n"
        "let answer = \\Grid.item",
        "answer", "any ReferenceWritableKeyPath<Grid, Int> & Sendable"),
    INVALID("mutating computed getter in path",
        "struct Grid { var item:Int { mutating get {1} } }\n"
        "let answer = \\Grid.item"),
    INVALID("throwing property in path",
        "struct Grid { var item:Int { get throws {1} } }\n"
        "let answer = \\Grid.item"),
    INVALID("async property in path",
        "struct Grid { var item:Int { get async {1} } }\n"
        "let answer = \\Grid.item"),
    TYPED("lift before binding outer generic",
        "struct Grid { subscript(i:Int) -> Int { i } }; func id<T>(_ v:T) -> T { v }\n"
        "let g:Grid? = nil; let answer = id(g?[0])",
        "answer", "Int?"),
    TYPED("lift key path before binding outer generic",
        "struct Grid { var item:Int }; func id<T>(_ v:T) -> T { v }\n"
        "let g:Grid? = nil; let answer = id(g?[keyPath: \\.item])",
        "answer", "Int?"),
    TYPED("flatten optional key path in generic context",
        "struct Grid { var item:Int? }; func id<T>(_ v:T) -> T { v }\n"
        "let g:Grid? = nil; let answer = id(g?[keyPath: \\.item])",
        "answer", "Int?"),
    TYPED("lift generic subscript into outer generic",
        "struct Grid<T> { subscript(i:T) -> T { i } }; func id<T>(_ v:T) -> T { v }\n"
        "let g:Grid<String>? = nil; let answer = id(g?[\"abc\"])",
        "answer", "String?"),
    TYPED("negative subscript argument in path",
        "struct Grid { subscript(i:Int) -> Int { i } }\n"
        "let answer = \\Grid.[-1]",
        "answer", "any KeyPath<Grid, Int> & Sendable"),
    TYPED("nested subscript argument in path",
        "struct Grid { subscript(i:Int) -> Int { i } }\n"
        "let answer = \\Grid.[[0][0]]",
        "answer", "any KeyPath<Grid, Int> & Sendable"),
};

/* Member cases. */
static const Case member_cases[] = {
    VALID("stored property finds a static member in a local function",
        "struct S { static let seed = 7; static let value: Int = { func read() -> Int { seed }; return read() }() }"),
    VALID("value type has a fixed Self in a stored value",
        "enum S { static let seed = 7; static let value = { Self.seed }() }"),
    VALID("a nested type needs no dynamic Self",
        "class S { enum Nested { static let seed = 7 }; static let value = Self.Nested.seed }"),
    VALID("a lazy value has self",
        "class S { let seed = 7; lazy var value: Int = { self.seed }() }"),
    VALID("a local variable named self can be captured",
        "struct S { static let value: Int = { let `self` = 7; return { [self] in self }() }() }"),
    VALID("a type in a stored value has its own self",
        "class S { static let value: Int = { struct N { let n = 7; func get() -> Int { self.n } }; return N().get() }() }"),
    VALID("a local function default can capture self",
        "struct S { let n: Int; func get() -> Int { func read(_ x: Int = self.n) -> Int { x }; return read() } }"),
    VALID("a local default can capture a later variable",
        "func get() -> Int { func read(_ x: Int = n) -> Int { x }; let n = 8; return read() }"),
    VALID("a later local in a default hides an instance property",
        "struct S { let n: String; func get() -> Int { func read(_ x: Int = n) -> Int { x }; let n = 8; return read() } }"),
    VALID("a later binding does not change a local captured by a default",
        "func get() -> Int { let n = 1; do { func read(_ x: Int = n) -> Int { x }; let n = \"no\"; return read() } }"),
    VALID("Self in a local default is outside the stored closure body",
        "class S { static let n = 7; static let value = { func read(_ x: Int = Self.n) -> Int { x }; return read() }() }"),
    VALID("unbound instance method in a static value",
        "struct S { func read() -> Int { 7 }; static let value = { read(S())() }() }"),
    INVALID("no implicit self parameter in a static value",
        "struct S { static let seed = 7; static let value = self.seed }"),
    INVALID("no implicit self parameter in a local function in a property initializer",
        "struct S { static let seed = 7; let value: Int = { func read() -> Int { self.seed }; return read() }() }"),
    INVALID("a local default cannot capture a missing self",
        "class S { static let n = 7; static let value = { func read(_ x: Int = self.n) -> Int { x }; return read() }() }"),
    INVALID("a local default cannot take a hidden member of the right type",
        "struct S { let n: Int; func get() -> Int { func read(_ x: Int = n) -> Int { x }; let n = \"no\"; return read() } }"),
    INVALID("no capture of missing self",
        "struct S { static let value: Int = { [self] in 1 }() }"),
    INVALID("no implicit instance property in a static value",
        "struct S { let n = 7; static let value = { func read() -> Int { n }; return read() }() }"),
    INVALID("an unbound method needs its instance",
        "struct S { func read() -> Int { 7 }; static let value: Int = { read() }() }"),
    INVALID("a hidden global does not supply an instance property",
        "let n = 4; struct S { let n = 7; static let value: Int = { n }() }"),
    INVALID("no super in a property initializer",
        "class Base { static let seed = 7 }; class S: Base { let value = super.seed }"),
    INVALID("class stored value has no dynamic Self",
        "class S { static let seed = 7; let value = Self.seed }"),
    INVALID("final class stored closure has no dynamic Self",
        "final class S { static let seed = 7; static let value: Int = { func read() -> Int { Self.seed }; return read() }() }"),
    INVALID("a local annotation in a class stored value requires dynamic Self",
        "class S { static let value: Int = { let value: Self? = nil; return value == nil ? 0 : 1 }() }"),
    INVALID("actor stored value has no dynamic Self",
        "actor S { static let seed = 7; static let value = Self.seed }"),
    INVALID("class stored value cannot construct Self",
        "final class S { let value: S? = Self() }"),
    INVALID("member default has no self",
        "struct S { static let seed = 7; static func read(_ n: Int = self.seed) {} }"),
    INVALID("class member default has no dynamic Self",
        "class S { static let seed = 7; func read(_ n: Int = Self.seed) {} }"),
    TYPED("conditional associated default",
        "protocol Readable { associatedtype Item; var item: Item { get } }\n"
        "extension Readable { func read() -> Item { item } }\n"
        "struct Box<T> { let item:T }\nextension Box:Readable where T: Hashable {}\n"
        "let result = Box(item: true).read()", "result", "Bool"),
    INVALID("conditional associated default mismatch",
        "protocol Readable { associatedtype Item; var item: Item { get } }\n"
        "extension Readable { func read() -> Item { item } }\n"
        "struct Box<T> { let item:T }\nextension Box:Readable where T: Hashable {}\n"
        "let result = Box(item: { 1 }).read()"),
    TYPED("conditional method default",
        "protocol Mark {}\nextension Mark { func label() -> String { \"ok\" } }\n"
        "struct Box<T> { let value:T }\nextension Box:Mark where T == Int {}\n"
        "let result = Box(value: 2).label()", "result", "String"),
    INVALID("conditional method mismatch",
        "protocol Mark {}\nextension Mark { func label() -> String { \"ok\" } }\n"
        "struct Box<T> { let value:T }\nextension Box:Mark where T == Int {}\n"
        "let result = Box(value: true).label()"),
    TYPED("conditional default with bounds",
        "protocol Mark {}\nextension Mark { var flag:Bool { true } }\n"
        "struct Box<T> { let value:T }\nextension Box:Mark where T: Hashable {}\n"
        "let result = Box(value: \"ok\").flag", "result", "Bool"),
    INVALID("conditional default bound mismatch",
        "protocol Mark {}\nextension Mark { var flag:Bool { true } }\nstruct Data {}\n"
        "struct Box<T> { let value:T }\nextension Box:Mark where T: Hashable {}\n"
        "let result = Box(value: Data()).flag"),
    TYPED("conditional generic witness",
        "protocol Mark {}\nstruct Box<T> { let value:T }\nextension Box:Mark where T == Int {}\n"
        "func use<M:Mark>(_ m:M)->Int { 1 }\nlet result = use(Box(value: 2))", "result", "Int"),
    INVALID("conditional generic witness mismatch",
        "protocol Mark {}\nstruct Box<T> { let value:T }\nextension Box:Mark where T == Int {}\n"
        "func use<M:Mark>(_ m:M)->Int { 1 }\nlet result = use(Box(value: true))"),
    TYPED("conditional inherited default",
        "protocol Root {}\nprotocol Mark: Root {}\nextension Root { func echo()->Self { self } }\n"
        "struct Box<T> { let value:T }\nextension Box:Root, Mark where T: Equatable {}\n"
        "let result = Box(value: true).echo().value", "result", "Bool"),
    INVALID("conditional inherited default mismatch",
        "protocol Root {}\nprotocol Mark: Root {}\nextension Root { func echo()->Self { self } }\n"
        "struct Box<T> { let value:T }\nextension Box:Root, Mark where T: Equatable {}\n"
        "let result = Box(value: { 3 }).echo()"),
    TYPED("conditional static default",
        "protocol Mark {}\nextension Mark { static var size:Int { 1 } }\n"
        "struct Box<T> {}\nextension Box: Mark where T == String {}\n"
        "let result = Box<String>.size", "result", "Int"),
    INVALID("conditional static default mismatch",
        "protocol Mark {}\nextension Mark { static var size:Int { 1 } }\n"
        "struct Box<T> {}\nextension Box: Mark where T == String {}\n"
        "let result = Box<Int>.size"),
    TYPED("conditional defaults with two requirements",
        "protocol Mark {}\nextension Mark { func number() -> Int { 1 } }\n"
        "struct Pair<A,B> { let a:A; let b:B }\nextension Pair: Mark where A == B, A: Hashable {}\n"
        "let result = Pair(a:true, b:true).number()", "result", "Int"),
    INVALID("conditional defaults two requirement mismatch",
        "protocol Mark {}\nextension Mark { func number() -> Int { 1 } }\n"
        "struct Pair<A,B> { let a:A; let b:B }\nextension Pair: Mark where A == B, A: Hashable {}\n"
        "let result = Pair(a:true, b:\"a\").number()"),
    INVALID("conditional default invalid bound method reference",
        "protocol Mark {}\nextension Mark { func number()->Int { 1 } }\n"
        "struct Box<T> { let value:T }\nextension Box: Mark where T == Int {}\n"
        "let result = Box(value:true).number"),
    TYPED("conditional default bound method reference",
        "protocol Mark {}\nextension Mark { func number()->Int { 1 } }\n"
        "struct Box<T> { let value:T }\nextension Box: Mark where T == Int {}\n"
        "let f = Box(value:1).number\nlet result = f()", "result", "Int"),
    TYPED("default associated constraint",
        "protocol Reader { associatedtype Item; var item: Item { get } }\n"
        "extension Reader where Item == Int { func load() -> Int { 1 } }\n"
        "struct Box<T>: Reader { let item:T }\nlet result = Box(item: 2).load()", "result", "Int"),
    INVALID("failed associated constraint",
        "protocol Reader { associatedtype Item; var item: Item { get } }\n"
        "extension Reader where Item == Int { func load() -> Int { 1 } }\n"
        "struct Box<T>: Reader { let item:T }\nlet result = Box(item: true).load()"),
    TYPED("default static Self property",
        "protocol Tag { init() }\nextension Tag { static var active: Self { Self() } }\n"
        "struct Node: Tag {}\nlet result = Node.active", "result", "Node"),
    TYPED("refining protocol wins",
        "protocol Root {}\nprotocol Child:Root {}\nextension Root { func load() -> Int { 1 } }\n"
        "extension Child { func load() -> Int { 2 } }\nstruct Node: Child {}\n"
        "let result = Node().load()", "result", "Int"),
    INVALID("conflicting default properties",
        "protocol A {}\nprotocol B {}\nextension A { var flag: Int { 1 } }\n"
        "extension B { var flag: Int { 2 } }\nstruct Node: A, B {}\nlet result = Node().flag"),
    TYPED("conditional property",
        "protocol A {}\nprotocol B {}\nextension A where Self: B { var flag: Int { 1 } }\n"
        "struct Node: A, B {}\nlet result = Node().flag", "result", "Int"),
    INVALID("failed conditional property",
        "protocol A {}\nprotocol B {}\nextension A where Self: B { var flag: Int { 1 } }\n"
        "struct Node: A {}\nlet result = Node().flag"),
    TYPED("default taking associated type",
        "protocol Container { associatedtype Element }\nextension Container { func echo(_ x:Element) -> Element { x } }\n"
        "struct Node: Container { typealias Element = String }\nlet result = Node().echo(\"hi\")", "result", "String"),
    INVALID("wrong associated argument",
        "protocol Container { associatedtype Element }\nextension Container { func echo(_ x:Element) -> Element { x } }\n"
        "struct Node: Container { typealias Element = String }\nlet result = Node().echo(true)"),
    TYPED("default for generic conformer",
        "protocol Tag {}\nextension Tag { func echo() -> Self { self } }\n"
        "struct Container<T>:Tag { let value: T }\nlet result = Container(value: true).echo().value", "result", "Bool"),
    TYPED("default instance method",
        "protocol Label {}\nextension Label { func label() -> String { \"ok\" } }\n"
        "struct Unit: Label {}\nlet result = Unit().label()", "result", "String"),
    TYPED("default requirement",
        "protocol Work { func run() -> Int }\nextension Work { func run() -> Int { 1 } }\n"
        "struct Job: Work {}\nlet result = Job().run()", "result", "Int"),
    TYPED("default requirement generic caller",
        "protocol Work { func run() -> Int }\nextension Work { func run() -> Int { 1 } }\n"
        "struct Job: Work {}\nfunc read<T:Work>(_ t:T)->Int { t.run() }\n"
        "let result = read(Job())", "result", "Int"),
    TYPED("default returning Self",
        "protocol Echo {}\nextension Echo { func echo() -> Self { self } }\n"
        "struct Note: Echo {}\nlet result = Note().echo()", "result", "Note"),
    TYPED("default taking Self",
        "protocol Item {}\nextension Item { func pair(_ other: Self) -> [Self] { [self, other] } }\n"
        "struct Note: Item {}\nlet result = Note().pair(Note())", "result", "[Note]"),
    TYPED("default property",
        "protocol Work {}\nextension Work { var duration: Int { 1 } }\n"
        "struct Job: Work {}\nlet result = Job().duration", "result", "Int"),
    TYPED("default static property",
        "protocol Work {}\nextension Work { static var label: String { \"ok\" } }\n"
        "struct Job: Work {}\nlet result = Job.label", "result", "String"),
    TYPED("default static method",
        "protocol Tag {}\nextension Tag { static func make(_ value: Self) -> Self { value } }\n"
        "struct Node: Tag {}\nlet result = Node.make(Node())", "result", "Node"),
    TYPED("enum adopts default",
        "protocol Tag {}\nextension Tag { func number() -> Int { 4 } }\n"
        "enum Mode: Tag { case active }\nlet result = Mode.active.number()", "result", "Int"),
    TYPED("class adopts default",
        "protocol Tag {}\nextension Tag { func number() -> Int { 4 } }\n"
        "final class Node: Tag {}\nlet result = Node().number()", "result", "Int"),
    TYPED("retroactive default",
        "protocol Tag {}\nstruct Node {}\nextension Node: Tag {}\n"
        "extension Tag { var active: Bool { true } }\nlet result = Node().active", "result", "Bool"),
    TYPED("refined protocol default",
        "protocol Parent {}\nprotocol Child: Parent {}\n"
        "extension Parent { func title() -> String { \"ok\" } }\n"
        "struct Node: Child {}\nlet result = Node().title()", "result", "String"),
    TYPED("diamond refinement",
        "protocol Base {}\nprotocol A: Base {}\nprotocol B: Base {}\n"
        "extension Base { func value() -> Int { 2 } }\n"
        "struct Node: A, B {}\nlet result = Node().value()", "result", "Int"),
    TYPED("concrete overload wins",
        "protocol Tag {}\nextension Tag { func number() -> Int { 1 } }\n"
        "struct Node: Tag { func number() -> Int { 5 } }\nlet result = Node().number()", "result", "Int"),
    TYPED("overloaded default survives",
        "protocol Tag {}\nextension Tag { func get(_ x:Int) -> Int { x } }\n"
        "struct Node: Tag { func get(_ x:String) -> String { x } }\n"
        "let result = Node().get(5)", "result", "Int"),
    TYPED("labelled default overload",
        "protocol Tag {}\nextension Tag { func get(value:Int = 3) -> Int { value } }\n"
        "struct Node: Tag { func get(text:String) -> String { text } }\n"
        "let result = Node().get()", "result", "Int"),
    TYPED("generic default",
        "protocol Label {}\nextension Label { func pass<T>(_ value:T) -> T { value } }\n"
        "struct Unit: Label {}\nlet result = Unit().pass(true)", "result", "Bool"),
    TYPED("associated default result",
        "protocol Reader { associatedtype Item; var item: Item { get } }\n"
        "extension Reader { func read() -> Item { item } }\n"
        "struct Box<T>: Reader { let item:T }\nlet result = Box(item: 2).read()", "result", "Int"),
    TYPED("constrained default",
        "protocol Tag {}\nprotocol Ready {}\nextension Tag where Self: Ready { func run() -> Int { 1 } }\n"
        "struct Node: Tag, Ready {}\nlet result = Node().run()", "result", "Int"),
    TYPED("default optional chain",
        "protocol Tag {}\nextension Tag { var id: Int { 1 } }\n"
        "struct Node: Tag {}\nlet node: Node? = nil\nlet result = node?.id", "result", "Int?"),
    TYPED("concrete extension overload",
        "struct Node {}\nextension Node { func label(_ value:Int) -> Int { value } }\n"
        "extension Node { func label(_ value:String) -> String { value } }\n"
        "let result = Node().label(\"ok\")", "result", "String"),
    VALID("mutating protocol extension",
        "protocol Tag {}\nextension Tag { mutating func reset() {} }\n"
        "struct Node: Tag {}\nfunc update() { var n = Node(); n.reset() }"),
    INVALID("missing conformance",
        "protocol Tag {}\nextension Tag { func number() -> Int { 1 } }\n"
        "struct Node {}\nlet result = Node().number()"),
    INVALID("wrong label in default",
        "protocol Tag {}\nextension Tag { func number(id:Int) -> Int { id } }\n"
        "struct Node: Tag {}\nlet result = Node().number(other: 3)"),
    INVALID("wrong argument type in default",
        "protocol Tag {}\nextension Tag { func number(_ id:Int) -> Int { id } }\n"
        "struct Node: Tag {}\nlet result = Node().number(false)"),
    INVALID("wrong Self for default",
        "protocol Tag {}\nextension Tag { func echo(_ value:Self) -> Self { value } }\n"
        "struct A: Tag {}\nstruct B: Tag {}\nlet result = A().echo(B())"),
    INVALID("protocol default static from instance",
        "protocol Tag {}\nextension Tag { static func make() -> Int { 2 } }\n"
        "struct Node: Tag {}\nlet result = Node().make()"),
    INVALID("constrained default not available",
        "protocol Tag {}\nprotocol Ready {}\nextension Tag where Self: Ready { func run() -> Int { 1 } }\n"
        "struct Node: Tag {}\nlet result = Node().run()"),
    INVALID("conflicting protocol defaults",
        "protocol A {}\nprotocol B {}\nextension A { func run() -> Int { 1 } }\n"
        "extension B { func run() -> Int { 2 } }\nstruct Node: A, B {}\nlet result = Node().run()"),
    INVALID("mutating protocol extension on let",
        "protocol Tag {}\nextension Tag { mutating func reset() {} }\n"
        "struct Node: Tag {}\nfunc update() { let n = Node(); n.reset() }"),
    VALID("mutating protocol extension on inout",
        "protocol Tag {}\nextension Tag { mutating func reset() {} }\n"
        "struct Node: Tag {}\nfunc update(_ n: inout Node) { n.reset() }"),
    VALID("property of class-bound protocol on parameter",
        "protocol P: AnyObject { var x: Int { get set } }\nprotocol Q: P {}\n"
        "func update<T: Q>(_ t: T) { t.x = 3 }"),
    INVALID("nonexistent member on conformer",
        "protocol Tag {}\nextension Tag { var id: Int { 1 } }\n"
        "struct Node: Tag {}\nlet result = Node().missing"),
    INVALID("wrong default property assignment",
        "protocol Tag {}\nextension Tag { var id: Int { 1 } }\n"
        "struct Node: Tag {}\nlet result: Bool = Node().id"),
};

/* A shared string table keeps the fixture independent of paths and the
 * binary writer. Offset zero denotes an absent type or name. */
typedef struct { char data[2048]; uint32_t used; } MemberNames;

static uint32_t member_name(MemberNames *tab, const char *name) {
    size_t n = strlen(name) + 1;
    if (n > sizeof(tab->data) - tab->used) abort();
    uint32_t off = tab->used;
    memcpy(tab->data + off, name, n);
    tab->used += (uint32_t)n;
    return off;
}

static void check_import(const RMod *const *mods, uint32_t count, const char *declarations,
                         const char *source, const char *expected) {
    Arena arena;
    arena_init(&arena, 16384);
    ParseResult parsed = {0};
    const SourceFile *files[2];
    files[0] = parse_source_file(&arena, source, (uint32_t)strlen(source), &parsed);
    if (!files[0] || !parsed.ok) abort();
    if (declarations) {
        files[1] = parse_source_file(&arena, declarations, (uint32_t)strlen(declarations), &parsed);
        if (!files[1] || !parsed.ok) abort();
    }
    TcContext *ctx = tc_create(NULL);
    for (uint32_t i = 0; i < count; ++i)
        if (!tc_add_rmod(ctx, mods[i]) || !tc_add_rmod(ctx, mods[i])) abort();
    TcResult result = {0};
    bool ok = tc_check_files(ctx, files, declarations ? 2 : 1, &result);
    char actual[128] = "<absent>";
    TcType *type = tc_lookup_global_type(ctx, "result");
    if (type) tc_format_type(ctx, type, actual, sizeof(actual));
    if (ok != (expected != NULL) || result.ok != ok || (result.error_count == 0) != ok ||
        (expected && strcmp(expected, actual))) {
        fprintf(stderr, "import case %s expected %s, got %s\n", source,
                expected ? expected : "diagnostic", actual);
        tc_print_diags(ctx, stderr);
        abort();
    }
    tc_destroy(ctx);
    arena_free(&arena);
}

static void check_conditional_import(const RMod *const *mods) {
    Arena arena;
    arena_init(&arena, 16384);
    ParseResult parsed = {0};
    const char *source = "let positive = Box(value:1)\nlet negative = Box(value:false)";
    const SourceFile *file = parse_source_file(&arena, source, (uint32_t)strlen(source), &parsed);
    if (!parsed.ok || !file) abort();
    TcOptions opts = {.mods = mods, .mod_count = 3};
    TcContext *ctx = tc_create(&opts);
    TcResult result = {0};
    if (!tc_check_file(ctx, file, &result)) abort();
    TcType *positive = tc_lookup_global_type(ctx, "positive");
    TcType *negative = tc_lookup_global_type(ctx, "negative");
    if (!positive || !negative || !tc_type_conforms_to(ctx, positive, "Label") ||
        tc_type_conforms_to(ctx, negative, "Label")) abort();
    tc_destroy(ctx);
    arena_free(&arena);
}

static void test_rmods(void) {
    MemberNames tab = {.used = 1};
#define NAME(s) member_name(&tab, s)
    RModHeader base = {.version = 2, .mod_name_off = NAME("Base"),
                       .nstructs = 3, .nfields = 3, .nenums = 1, .nenum_cases = 1};
    RMod2ExtHeader metadata = {.version = 2, .nstruct_meta = 3,
        .nenum_meta = 1, .ngeneric_params = 2, .nprotocols = 2, .nproto_reqs = 2,
        .nclasses = 2, .nclass_fields = 1, .nvtable_entries = 1, .nmembers = 6, .next_params = 2};
    RModStruct types[] = {
        {.name_off = NAME("Node"), .field_count = 1, .conformances_off = NAME("Label")},
        {.name_off = NAME("Box"), .field_start = 1, .field_count = 1},
        {.name_off = NAME("Reading"), .field_start = 2, .field_count = 1, .conformances_off = NAME("Reader")}
    };
    RModField fields[] = {
        {.name_off = NAME("id"), .type_off = NAME("Int"), .is_let = 1},
        {.name_off = NAME("value"), .type_off = NAME("T"), .is_let = 1},
        {.name_off = NAME("item"), .type_off = NAME("String"), .is_let = 1}
    };
    RMod2StructMeta structs[] = {
        {.member_count = 4},
        {.generic_count = 1, .member_start = 4, .member_count = 1},
        {0}
    };
    RMod2GenericParam gps[] = {
        {.name_off = NAME("T")},
        {.name_off = NAME("U"), .constraints_off = NAME("Swift.Hashable")}
    };
    RModEnum mode = {.name_off = NAME("Mode"), .case_count = 1};
    RModEnumCase active = {.name_off = NAME("active")};
    RMod2EnumMeta enum_meta = {.member_start = 5, .member_count = 1};
    RModParam params[] = {
        {.label_off = NAME("by"), .name_off = NAME("n"), .type_off = NAME("Int"), .flags = RMOD_PARAM_HAS_DEFAULT},
        {.label_off = NAME("_"), .name_off = NAME("value"), .type_off = NAME("U")}
    };
    RMod2Member inline_members[] = {
        {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("advance"), .type_or_ret_off = NAME("Self"), .param_count = 1},
        {.kind = RMOD2_MEMBER_VAR, .name_off = NAME("name"), .type_or_ret_off = NAME("String"),
         .flags = RMOD2_FLAG_COMPUTED | RMOD2_FLAG_HAS_GETTER},
        {.kind = RMOD2_MEMBER_LET, .name_off = NAME("origin"), .type_or_ret_off = NAME("Node"),
         .flags = RMOD2_FLAG_STATIC},
        {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("accept"), .type_or_ret_off = NAME("[U]"),
         .generic_start = 1, .generic_count = 1, .param_start = 1, .param_count = 1},
        {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("read"), .type_or_ret_off = NAME("T")},
        {.kind = RMOD2_MEMBER_VAR, .name_off = NAME("visible"), .type_or_ret_off = NAME("Bool"),
         .flags = RMOD2_FLAG_HAS_GETTER}
    };
    RMod2Protocol protocols[] = {
        {.name_off = NAME("Label"), .req_count = 1},
        {.name_off = NAME("Reader"), .associated_types_off = NAME("Item"), .req_start = 1, .req_count = 1}
    };
    RMod2ProtoReq requirements[] = {
        {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("label"), .return_type_off = NAME("String")},
        {.kind = RMOD2_MEMBER_VAR, .name_off = NAME("item"), .return_type_off = NAME("Self.Item"),
         .flags = RMOD2_FLAG_HAS_GETTER}
    };
    RMod2Class classes[] = {
        {.name_off = NAME("Root"), .field_count = 1, .vtable_count = 1},
        {.name_off = NAME("Child"), .superclass_off = NAME("Base.Root")}
    };
    RModField class_field = {.name_off = NAME("score"), .type_off = NAME("Double")};
    RMod2VTableEntry method = {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("check"),
                               .return_type_off = NAME("Bool")};
    RMod core = {.hdr = &base, .strtab = tab.data, .strtab_size = sizeof(tab.data),
        .has_v2 = true, .v2_hdr = &metadata, .structs = types, .fields = fields, .struct_meta = structs,
        .enums = &mode, .enum_cases = &active, .enum_meta = &enum_meta, .generic_params = gps,
        .members = inline_members, .ext_params = params, .protocols = protocols, .proto_reqs = requirements,
        .classes = classes, .class_fields = &class_field, .vtable_entries = &method};

    RModHeader extra = {.version = 2, .mod_name_off = NAME("Extra"),
                        .nfuncs = 1, .nconsts = 1};
    RMod2ExtHeader ext_meta = {.version = 2, .nextensions = 6, .nwitness_tables = 2,
                               .nmembers = 6, .next_params = 1};
    RMod2WitnessTable witnesses[] = {
        {.conforming_type_off = NAME("Base.Child"), .protocol_name_off = NAME("Base.Label")},
        {.conforming_type_off = NAME("Base.Box<T>"), .protocol_name_off = NAME("Base.Label"),
         .where_clause_off = NAME("T == Swift.Int"), .flags = RMOD2_WT_CONDITIONAL}
    };
    RModFunc legacy = {.name_off = NAME("Base.Node.legacy"), .return_type_off = NAME("UInt")};
    RModConst legacy_const = {.name_off = NAME("Base.Node.count"), .type_off = NAME("Int")};
    RMod2Extension exts[] = {
        {.extended_type_off = NAME("Base.Node"), .member_count = 2},
        {.extended_type_off = NAME("Base.Label"), .member_start = 2, .member_count = 1},
        {.extended_type_off = NAME("Base.Reader"), .member_start = 3, .member_count = 1},
        {.extended_type_off = NAME("Base.Box"), .member_start = 4, .member_count = 1,
         .flags = RMOD2_FLAG_CONDITIONAL, .conformances_off = NAME("Base.Label"),
         .where_clause_off = NAME("T == Swift.Int")},
        {.extended_type_off = NAME("Main.Local"), .member_start = 5, .member_count = 1},
        {.extended_type_off = NAME("Base.Mode"), .conformances_off = NAME("Base.Label")}
    };
    RMod2Member members[] = {
        {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("renamed"), .type_or_ret_off = NAME("Base.Node"),
         .param_count = 1},
        {.kind = RMOD2_MEMBER_VAR, .name_off = NAME("enabled"), .type_or_ret_off = NAME("Bool"),
         .flags = RMOD2_FLAG_HAS_GETTER | RMOD2_FLAG_HAS_SETTER},
        {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("label"), .type_or_ret_off = NAME("String")},
        {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("readItem"), .type_or_ret_off = NAME("Self.Item")},
        {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("onlyInt"), .type_or_ret_off = NAME("Int")},
        {.kind = RMOD2_MEMBER_FUNC, .name_off = NAME("localValue"), .type_or_ret_off = NAME("Bool")}
    };
    RModParam ext_param = {.label_off = NAME("to"), .name_off = NAME("text"), .type_off = NAME("String")};
    RMod extensions = {.hdr = &extra, .strtab = tab.data, .strtab_size = sizeof(tab.data),
        .has_v2 = true, .v2_hdr = &ext_meta, .extensions = exts, .members = members,
        .ext_params = &ext_param, .funcs = &legacy, .consts = &legacy_const, .witness_tables = witnesses};
    RModHeader other = {.version = 1, .mod_name_off = NAME("Other"), .nstructs = 1};
    RModStruct shadow = {.name_off = NAME("Node")};
    RMod sibling = {.hdr = &other, .strtab = tab.data, .strtab_size = sizeof(tab.data), .structs = &shadow};
    memcpy(base.magic, RMOD2_MAGIC, sizeof(base.magic));
    memcpy(extra.magic, RMOD2_MAGIC, sizeof(extra.magic));
    memcpy(metadata.magic, RMOD2_EXT_MAGIC, sizeof(metadata.magic));
    memcpy(ext_meta.magic, RMOD2_EXT_MAGIC, sizeof(ext_meta.magic));
    memcpy(other.magic, RMOD_MAGIC, sizeof(other.magic));
#undef NAME
    for (int reverse = 0; reverse < 2; ++reverse) {
        const RMod *mods[] = {&sibling, reverse ? &core : &extensions, reverse ? &extensions : &core};
        static const struct { const char *source, *type; } cases[] = {
            {"let result = Base.Node(id:1).advance().name", "String"},
            {"let result = Base.Node.origin.advance(by:2).id", "Int"},
            {"let result = Base.Node.origin.accept(true)", "[Bool]"},
            {"let result = Base.Node.origin.renamed(to:\"x\").enabled", "Bool"},
            {"let result = Base.Node.origin.label()", "String"},
            {"let result = Base.Node.origin.legacy()", "UInt"},
            {"let result = Base.Node.count", "Int"},
            {"let result = Mode.active.visible", "Bool"},
            {"let result = Mode.active.label()", "String"},
            {"let result = Box(value:\"x\").read()", "String"},
            {"let result = Box(value:1).onlyInt()", "Int"},
            {"let result = Box(value:1).label()", "String"},
            {"let result = Box(value:false).label()", NULL},
            {"func use<T:Label>(_ x:T)->Int { 1 }\nlet result = use(Box(value:1))", "Int"},
            {"func use<T:Label>(_ x:T)->Int { 1 }\nlet result = use(Box(value:false))", NULL},
            {"let result = Box(value:false).label", NULL},
            {"let result = Reading(item:\"x\").readItem()", "String"},
            {"func get<T: Label>(_ t:T)->String { t.label() }\nlet result = get(Base.Node.origin)", "String"},
            {"let child: Child? = nil\nlet result = child?.check()", "Bool?"},
            {"let child: Child? = nil\nlet result = child?.score", "Double?"},
            {"let child: Child? = nil\nlet result = child?.label()", "String?"},
            {"func update(_ n:inout Base.Node) { n.enabled = true }\nlet result = Base.Node.origin.enabled", "Bool"},
            {"struct Local {}\nlet result = Local().localValue()", "Bool"},
            {"let result = Base.Node.origin.advance(step:2)", NULL},
            {"let result = Base.Node.origin.renamed(to:false)", NULL},
            {"let result = Base.Node.origin.missing()", NULL},
            {"let result = Base.Node.enabled", NULL},
            {"let result = Other.Node().legacy()", NULL},
            {"let result: Other.Node = Base.Node.origin", NULL},
            {"let result = Other.Node.count", NULL},
            {"let result = Other.Node().renamed(to:\"x\")", NULL},
            {"let result = Box(value:\"x\").onlyInt()", NULL},
            {"let result = Base.Node.origin.accept({ 1 })", NULL},
            {"func mutate(_ n:inout Base.Node) { n.name = \"x\" }", NULL}
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
            check_import(mods, 3, NULL, cases[i].source, cases[i].type);
        check_import(mods, 3, "extension Base.Node { func text() -> String { name } }",
                     "let result = Base.Node.origin.text()", "String");
        check_import(mods, 3, "struct Local: Label {}",
                     "let result = Local().label()", "String");
        /* Verify each record independently, in both import orders. */
        uint32_t saved = exts[3].conformances_off;
        exts[3].conformances_off = 0;
        check_conditional_import(mods);
        check_import(mods, 3, NULL, "let result = Box(value:1).label()", "String");
        check_import(mods, 3, NULL, "let result = Box(value:true).label()", NULL);
        uint32_t condition = witnesses[1].where_clause_off;
        witnesses[1].where_clause_off = member_name(&tab, "where T: Swift.Hashable");
        check_import(mods, 3, NULL, "let result = Box(value:true).label()", "String");
        check_import(mods, 3, NULL, "let result = Box(value:{ 1 }).label()", NULL);
        witnesses[1].where_clause_off = 0;
        check_import(mods, 3, NULL, "let result = Box(value:true).label()", NULL);
        witnesses[1].where_clause_off = condition;
        exts[3].conformances_off = saved;
        ext_meta.nwitness_tables = 1;
        check_conditional_import(mods);
        check_import(mods, 3, NULL, "let result = Box(value:1).label()", "String");
        check_import(mods, 3, NULL, "let result = Box(value:true).label()", NULL);
        ext_meta.nwitness_tables = 2;
    }
    check_import(NULL, 0, "protocol Mark {}\nstruct Local: Mark {}",
                 "extension Mark { func copy() -> Self { self } }\nlet result = Local().copy()", "Local");
    const RMod *mods[] = {&core, &extensions};
    exts[3].where_clause_off = member_name(&tab, "T ==");
    check_import(mods, 2, NULL, "let result = Box(value:1).onlyInt()", NULL);
    exts[0].member_start = UINT32_MAX;
    check_import(mods, 2, NULL, "let result = Base.Node.origin.enabled", NULL);
    inline_members[0].param_start = UINT32_MAX;
    check_import(mods, 2, NULL, "let result = Base.Node.origin.advance()", NULL);
}

/* Test driver. */
static unsigned checks, failures;

static const Case solution_cases[] = {
    VALID("priority fallback solution",
          "func pick(_ p: TaskPriority?) -> TaskPriority { p ?? .medium }"),
    VALID("range solution",
          "func digits() -> ClosedRange<UInt8> { 0...9 }"),
    TYPED("optional invocation solution",
          "let run: (() -> Void)? = nil\nlet value = run?()", "value", "Void?"),
    TYPED("empty closure solution",
          "func perform<T>(_ cb: () -> T) -> T { cb() }\nlet value = perform {}", "value", "Void"),
    TYPED("generic subscript solution",
          "struct Echo { subscript<T>(value: T) -> T { value } }\nlet value = Echo()[\"text\"]", "value", "String"),
    VALID("literal conversion solution",
          "func scale(_ g: Double) -> Double { g * 27 }"),
};

enum { Q_PRIORITY, Q_RANGE, Q_OPTIONAL, Q_EMPTY, Q_SUBSCRIPT, Q_LITERAL };

#define QUERY(test) do { \
    if (!(test)) { \
        fprintf(stderr, "%s failed query %s\n", c->name, #test); \
        ++failures; \
        return; \
    } \
} while (0)

static bool is_type(const TcContext *ctx, const TcType *type, const char *name) {
    char text[128];
    if (!type) return false;
    tc_format_type(ctx, type, text, sizeof(text));
    return !strcmp(text, name);
}

static void check_solution(const Case *c, const SourceFile *file, const TcContext *ctx) {
    QUERY(file->decl_count);
    const AstDecl *first = file->decls[0];
    if (c == &solution_cases[Q_PRIORITY] || c == &solution_cases[Q_RANGE] ||
        c == &solution_cases[Q_LITERAL]) {
        QUERY(first->kind == DECL_FUNC && first->as.func_decl.body_count == 1);
        const AstStmt *stmt = first->as.func_decl.body[0];
        QUERY(stmt->kind == STMT_EXPR && stmt->as.expr->kind == EXPR_BINARY);
        const AstExpr *expr = stmt->as.expr;
        const AstExpr *lhs = expr->as.op_expr.lhs, *rhs = expr->as.op_expr.rhs;
        if (c == &solution_cases[Q_PRIORITY]) {
            QUERY(is_type(ctx, tc_expr_type(ctx, expr), "TaskPriority"));
            QUERY(is_type(ctx, tc_expr_type(ctx, lhs), "TaskPriority?"));
            QUERY(is_type(ctx, tc_implicit_member_base(ctx, rhs), "TaskPriority"));
        } else if (c == &solution_cases[Q_RANGE]) {
            QUERY(is_type(ctx, tc_expr_type(ctx, expr), "ClosedRange<UInt8>"));
            QUERY(is_type(ctx, tc_expr_type(ctx, lhs), "UInt8"));
            QUERY(is_type(ctx, tc_expr_type(ctx, rhs), "UInt8"));
        } else {
            QUERY(is_type(ctx, tc_expr_type(ctx, expr), "Double"));
            QUERY(is_type(ctx, tc_expr_type(ctx, rhs), "Double"));
        }
    } else if (c == &solution_cases[Q_OPTIONAL] || c == &solution_cases[Q_EMPTY] ||
               c == &solution_cases[Q_SUBSCRIPT]) {
        QUERY(file->decl_count == 2 && file->decls[1]->kind == DECL_LET);
        const AstDecl *binding = file->decls[1];
        const AstExpr *expr = binding->as.var_decl.bindings[0].init;
        const TcCallResolution *call = tc_resolved_call(ctx, expr);
        QUERY(is_type(ctx, tc_binding_type(ctx, binding, 0), c->type));
        QUERY(is_type(ctx, tc_expr_type(ctx, expr), c->type));
        QUERY(call && is_type(ctx, call->result_type, c->type));
        if (c == &solution_cases[Q_OPTIONAL]) {
            QUERY(!call->argument_count && !call->parameter_count);
        } else {
            QUERY(call->argument_count == 1 && call->parameter_count == 1);
            QUERY(call->argument_to_parameter[0] == 0);
            uint32_t n = 0;
            const TcGenericBinding *subs = tc_generic_substitutions(ctx, expr, &n);
            QUERY(subs && n == 1 && sv_eq_cstr(subs[0].name, "T"));
            QUERY(is_type(ctx, subs[0].type, c->type));
            TcType *arg = tc_call_argument_type(ctx, expr, 0);
            if (c == &solution_cases[Q_EMPTY]) {
                QUERY(tc_resolved_overload(ctx, expr) == first);
                QUERY(arg && arg->kind == TC_TY_FUNC && !arg->as.func.param_count);
                QUERY(is_type(ctx, arg->as.func.ret, "Void"));
            } else {
                QUERY(first->kind == DECL_STRUCT && first->as.type_decl.member_count);
                QUERY(tc_resolved_overload(ctx, expr) == first->as.type_decl.members[0]);
                QUERY(is_type(ctx, arg, "String"));
            }
        }
    }
}
#undef QUERY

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
        if (ok && c->valid) check_solution(c, file, ctx);
        tc_destroy(ctx);
    }
    arena_free(&arena);
}

/* The pattern in front of `as`. */
static const Case cast_pattern_cases[] = {
    VALID("name before as",
          "func f(_ x: Any) -> Int { switch x { case (let v) as Int: return v; default: return 0 } }"),
    VALID("names of a tuple before as",
          "func f(_ x: Any) -> Int { switch x { case (let a, let b) as (Int, Int): return a + b; default: return 0 } }"),
    VALID("payload before as",
          "enum E: Error { case a(Int), b }\nfunc f() throws {}\n"
          "func g() -> Int { do { try f(); return 0 } catch (.a(let v)) as E { return v } catch { return 1 } }"),
    INVALID("name before as has the type behind it",
            "func f(_ x: Any) -> Int { switch x { case (let v) as String: return v; default: return 0 } }"),
    INVALID("one case before as is not all of the type",
            "enum K { case a, b }\nfunc f(_ k: K) -> Int { switch k { case (.a) as K: return 1 } }"),
    VALID("every case before as",
          "enum K { case a, b }\nfunc f(_ k: K) -> Int { switch k { case (.a) as K: return 1; case (.b) as K: return 2 } }"),
    VALID("a name before as is all of the type",
          "func f(_ x: Int) -> Int { switch x { case (let y) as Int: return y } }"),
    VALID("a wildcard before as is all of the type",
          "func f(_ x: Int) -> Int { switch x { case _ as Int: return 1 } }"),
    VALID("is alone is all of the type",
          "func f(_ x: Int) -> Int { switch x { case is Int: return 1 } }"),
};

/* `isolated` need not be the first word of a parameter. */
static const Case specifier_cases[] = {
    VALID("isolated after another word",
          "actor A { var n = 1 }\nfunc f(_ a: sending isolated A) -> Int { a.n }"),
    INVALID("no isolated",
            "actor A { var n = 1 }\nfunc f(_ a: sending A) -> Int { a.n }"),
};

/* Optional callbacks, optional-chain force unwraps, chained calls, and conditional bindings. */
static const Case conditional_binding_cases[] = {
    VALID("optional callback property in if let and guard let",
          "struct S { var cb: (() -> Int)?; var opt: Optional<() -> Int> = nil }\n"
          "func f(_ s: S) -> Int { guard let a = s.cb else { return 0 }; if let b = s.opt { return a() + b() }; return a() }"),
    VALID("optional chaining on callback property",
          "struct S { var cb: () -> Int = { 1 }; var opt: (() -> Int)? }\n"
          "func f(_ s: S?) -> Int { guard let a = s?.cb else { return 0 }; if let b = s?.opt { return a() + b() }; return a() }"),
    VALID("shorthand conditional binding in constrained generic extension",
          "struct Box<T> { var value: T }\n"
          "extension Box where T == (() -> Int)? { func f() -> Int { if let value { return value() }; return 0 } }"),
    VALID("shorthand conditional binding in constrained associated-type extension",
          "protocol P { associatedtype CB; var cb: CB { get } }\n"
          "extension P where CB == (() -> Int)? { func f() -> Int { if let cb { return cb() }; return 0 } }"),
    VALID("shorthand conditional binding inherited from generic superclass",
          "class Base<T> { var cb: T; init(_ cb: T) { self.cb = cb } }\n"
          "class Sub: Base<(() -> Int)?> { func f() -> Int { if let cb { return cb() }; return 0 } }"),
    VALID("bare optional callback property shadowing method of same name",
          "struct S { func handler(_ x: Int) -> Int { x }; var handler: (() -> Int)?\n"
          "  func f() -> Int { let m: (Int) -> Int = handler; if let h = handler { return h() + m(1) }; return 0 } }"),
    VALID("member optional callback property shadowing method of same name",
          "struct S { func handler(_ x: Int) -> Int { x }; var handler: (() -> Int)?\n"
          "  func f() -> Int { let m: (Int) -> Int = self.handler; if let h = self.handler { return h() + m(1) }; return 0 } }"),
    VALID("force unwrap inside optional chain keeps outer optionality",
          "struct I { var v: Int; var cb: () -> Int }\n"
          "struct O { var inner: I?; var cb: (() -> Int)? }\n"
          "func f(_ o: O?) -> Int {\n"
          "  if let i = o?.inner!, let v = o?.inner!.v, let g = o?.inner!.cb, let h = o?.cb!, let r = o?.cb!() {\n"
          "    return i.v + v + g() + h() + r\n"
          "  }\n"
          "  return 0\n"
          "}"),
    VALID("calling chained function and subscript results in conditional binding",
          "struct O { var curried: (() -> (Int) -> Int)?; func make() -> (Int) -> Int { { $0 } }; var arr: [(Int) -> Int] = [] }\n"
          "func f(_ o: O?, _ p: O) -> Int {\n"
          "  if let a = o?.make()(1), let b = o?.arr[0](2), let c = p.curried?()(3) { return a + b + c }\n"
          "  return 0\n"
          "}"),
    TYPED("force unwrap inside optional chain has Optional type",
          "struct I { var v = 1 }; struct O { var i: I? }; func f(_ o: O?) -> I? { o?.i! }\n"
          "let o: O? = nil; let answer = o?.i!",
          "answer", "I?"),
    TYPED("force unwrap after parens removes Optional",
          "struct I { var v = 1 }; struct O { var i: I? }\n"
          "let o: O? = O(i: I()); let answer = (o?.i)!",
          "answer", "I"),
    INVALID("non-optional callback in if let",
            "struct S { var cb: () -> Int = { 1 } }\nfunc f(_ s: S) -> Int { if let c = s.cb { return c() }; return 0 }"),
    INVALID("non-optional callback in guard let",
            "func make() -> () -> Int { { 1 } }\nfunc f() -> Int { guard let c = make() else { return 0 }; return c() }"),
    INVALID("parenthesized force unwrap in if let",
            "struct I { var v = 1 }; struct O { var i: I? }\nfunc f(_ o: O?) -> Int { if let x = (o?.i)! { return x.v }; return 0 }"),
    INVALID("force unwrap of non-optional step inside optional chain",
            "struct I { var v = 1 }; struct O { var i = I() }\nfunc f(_ o: O?) { _ = o?.i! }"),
    INVALID("assigning optional-chain force unwrap to non-optional",
            "struct I { var v = 1 }; struct O { var i: I? }\nfunc f(_ o: O?) { let _: I = o?.i! }"),
    INVALID("force unwrap of non-optional callback inside optional chain",
            "struct O { var cb: () -> Int = { 1 } }\nfunc f(_ o: O?) { _ = o?.cb!() }"),
    INVALID("optional chain on non-optional callback inside optional chain",
            "struct O { var cb: () -> Int = { 1 } }\nfunc f(_ o: O?) { _ = o?.cb?() }"),
};

/* Exclusivity cases. */
static const Case exclusivity_cases[] = {
    INVALID("implicit self property passed inout to mutating method",
            "struct M {\n"
            "  var cur: [Int] = []\n"
            "  mutating func add(_ x: Int, to out: inout [Int]) { out.append(x) }\n"
            "  mutating func run() { add(1, to: &cur) }\n"
            "}"),
    INVALID("explicit self property passed inout to mutating method",
            "struct M {\n"
            "  var cur: [Int] = []\n"
            "  mutating func add(_ x: Int, to out: inout [Int]) { out.append(x) }\n"
            "  mutating func run() { self.add(1, to: &self.cur) }\n"
            "}"),
    INVALID("local struct property passed inout to own mutating method",
            "struct M {\n"
            "  var cur: [Int] = []\n"
            "  mutating func add(_ x: Int, to out: inout [Int]) { out.append(x) }\n"
            "}\n"
            "func f() { var m = M(); m.add(1, to: &m.cur) }"),
    VALID("local copy passed inout to mutating method",
          "struct M {\n"
          "  var cur: [Int] = []\n"
          "  mutating func add(_ x: Int, to out: inout [Int]) { out.append(x) }\n"
          "  mutating func run() { var copy = cur; add(1, to: &copy); cur = copy }\n"
          "}"),
    VALID("class property passed inout to mutating method on struct",
          "final class Box { var items: [Int] = [] }\n"
          "struct M {\n"
          "  let box = Box()\n"
          "  mutating func add(_ x: Int, to out: inout [Int]) { out.append(x) }\n"
          "  mutating func run() { add(1, to: &box.items) }\n"
          "}"),
};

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
        SUITE(return_cases), SUITE(numeric_cases), SUITE(projection_cases), SUITE(member_cases),
        SUITE(solution_cases), SUITE(cast_pattern_cases), SUITE(specifier_cases),
        SUITE(conditional_binding_cases), SUITE(exclusivity_cases)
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
    test_rmods();
    printf("%u source cases, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

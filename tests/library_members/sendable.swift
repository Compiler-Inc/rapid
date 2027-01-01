//# bound of a function
class C {}
func f<T: Sendable>(_ t: T) {}
func g(_ c: C) { f(c) }
//# bound of a function, right
struct V { var n = 1 }
func f<T: Sendable>(_ t: T) {}
func g(_ v: V) { f(v) }
//# another bound missing
class C {}
func f<T: Sendable & Equatable>(_ t: T) {}
func g(_ c: C) { f(c) }
//# where clause
class C {}
struct Box<T> { var t: T }
func f<T>(_ t: Box<T>) where T: Sendable {}
func g(_ c: Box<C>) { f(c) }
//# parameter without the bound
func f<T: Sendable>(_ t: T) {}
func g<U>(_ u: U) { f(u) }
//# parameter with the bound
func f<T: Sendable>(_ t: T) {}
func g<U: Sendable>(_ u: U) { f(u) }
//# parameter with another bound
func f<T: Sendable>(_ t: T) {}
func g<U: Equatable>(_ u: U) { f(u) }
//# plain any protocol
protocol P {}
func f<T: Sendable>(_ t: T) {}
func g(_ p: any P) { f(p) }
//# any protocol that is Sendable
protocol P: Sendable {}
func f<T: Sendable>(_ t: T) {}
func g(_ p: any P) { f(p) }
//# Any for a bound
func f<T: Sendable>(_ t: T) {}
func g(_ p: Any) { f(p) }
//# function for a bound
func f<T: Sendable>(_ t: T) {}
func g(_ p: @escaping () -> Int) { f(p) }
//# Sendable function for a bound
func f<T: Sendable>(_ t: T) {}
func g(_ p: @escaping @Sendable () -> Int) { f(p) }
//# array of a class
class C {}
func f<T: Sendable>(_ t: T) {}
func g(_ p: [C]) { f(p) }
//# tuple with a class
class C {}
func f<T: Sendable>(_ t: T) {}
func g(_ p: (Int, C)) { f(p) }
//# box of Sendable
class C {}
func g(_ c: C) -> any Sendable { c }
//# box of Sendable, let
class C {}
func g(_ c: C) { let a: any Sendable = c; _ = a }
//# box of Sendable, right
func g(_ c: [Int: String]) { let a: any Sendable = c; _ = a }
//# box of Sendable from Any
func g(_ c: Any) { let a: any Sendable = c; _ = a }
//# box of Sendable from a parameter
func g<T>(_ c: T) { let a: any Sendable = c; _ = a }
//# box of a composition
protocol P {}
class C: P {}
func g(_ c: C) { let a: any P & Sendable = c; _ = a }
//# box of a composition without P
protocol P {}
class C {}
func g(_ c: C) { let a: any P & Sendable = c; _ = a }
//# box of a composition from its protocol
protocol P {}
func g(_ c: any P) { let a: any P & Sendable = c; _ = a }
//# argument of Sendable
class C {}
func f(_ a: any Sendable) {}
func g(_ c: C) { f(c) }
//# dictionary of Sendable
class C {}
func g(_ c: C) { let a: [String: any Sendable] = ["a": c, "b": 1]; _ = a }
//# array of Sendable from an array
class C {}
func g(_ c: [C]) { let a: [any Sendable] = c; _ = a }
//# cast to Sendable
class C {}
func g(_ c: C) { let a = c as any Sendable; _ = a }
//# conditional cast to Sendable
func g(_ c: Any) { let a = c as? any Sendable; _ = a }
//# function to Sendable function
func g(_ f: @escaping () -> Int) { let a: @Sendable () -> Int = f; _ = a }
//# argument for a Sendable function
func h(_ f: @escaping @Sendable () -> Int) {}
func g(_ f: @escaping () -> Int) { h(f) }
//# global function as a Sendable one
func one() -> Int { 1 }
let a: @Sendable () -> Int = one
//# method as a Sendable function
class C { func one() -> Int { 1 } }
func g(_ c: C) { let a: @Sendable () -> Int = c.one; _ = a }
//# wrong function for a Sendable one
func g(_ f: @escaping () -> Int) { let a: @Sendable () -> String = f; _ = a }
//# stated on a struct with a class
class C {}
struct S: Sendable { var c: C }
//# stated on an enum with a class
class C {}
enum E: Sendable { case a(C) }
//# stated on a struct, right
struct S: Sendable { var c: [Int] }
//# stated on a generic struct
struct S<T>: Sendable { var c: T }
//# stated on a class with a var
final class D: Sendable { var n = 1 }
//# stated on a class that is not final
class D: Sendable { let n = 1 }
//# stated on a final class
final class D: Sendable { let n = 1 }
//# stated with a superclass
class C {}
final class D: C, Sendable { let n = 1 }
//# unchecked
class D: @unchecked Sendable { var n = 1 }
func f<T: Sendable>(_ t: T) {}
func g(_ d: D) { f(d) }
//# protocol that is Sendable
protocol P: Sendable {}
class D: P { var n = 1 }
//# protocol that is Sendable, struct
class C {}
protocol P: Sendable {}
struct D: P { var n: C }
//# associated type
class C {}
protocol P { associatedtype A: Sendable }
struct D: P { typealias A = C }
//# associated type, right
protocol P { associatedtype A: Sendable }
struct D: P { typealias A = Int }
//# error with a class
class C {}
struct D: Error { var n: C }
//# error that is a class
class D: Error { var n = 1 }
//# generic type with the bound
class C {}
struct Box<T: Sendable> { var t: T }
func g(_ b: Box<C>) {}
//# generic type with the bound, made
class C {}
struct Box<T: Sendable> { var t: T }
func g(_ c: C) { _ = Box(t: c) }
//# extension for Sendable
class C {}
struct Box<T> { var t: T }
extension Box where T: Sendable { func h() {} }
func g(_ b: Box<C>) { b.h() }
//# extension for Sendable and more
class C {}
struct Box<T> { var t: T }
extension Box where T: Sendable, T: Equatable { func h() {} }
func g(_ b: Box<C>) { b.h() }
//# overload that needs Sendable
class C {}
func f<T: Sendable>(_ t: T) -> Int { 1 }
func f<T>(_ t: T) -> String { "" }
func g(_ c: C) { let a = f(c); let b: String = a; _ = b }
//# overload that needs Sendable, the other
class C {}
func f<T: Sendable>(_ t: T) -> Int { 1 }
func f<T>(_ t: T) -> String { "" }
func g(_ c: C) { let a = f(c); let b: Int = a; _ = b }
//# overload that has Sendable
func f<T: Sendable>(_ t: T) -> Int { 1 }
func f<T>(_ t: T) -> String { "" }
func g(_ c: Int) { let a = f(c); let b: Int = a; _ = b }
//# overload of boxes
class C {}
func f(_ t: any Sendable) -> Int { 1 }
func f(_ t: Any) -> String { "" }
func g(_ c: C) { let a = f(c); let b: String = a; _ = b }
//# metatype
func f<T: SendableMetatype>(_ t: T.Type) {}
func g<U>(_ u: U.Type) { f(u) }
//# metatype of a class
class C {}
func f<T: SendableMetatype>(_ t: T) {}
func g(_ c: C) { f(c) }
//# metatype of a plain box
protocol P {}
func f<T: SendableMetatype>(_ t: T) {}
func g(_ c: any P) { f(c) }
//# capture of a class
class C { var n = 1 }
func h(_ f: @escaping @Sendable () -> Void) {}
func g() { let c = C(); h { c.n = 2 } }
//# capture of a parameter of a class
class C { var n = 1 }
func h(_ f: @escaping @Sendable () -> Void) {}
func g(_ c: C) { h { _ = c.n } }
//# capture of a var
func h(_ f: @escaping @Sendable () -> Void) {}
func g() { var n = 1; h { n += 1 }; n = 2 }
//# capture of a var that is read
func h(_ f: @escaping @Sendable () -> Void) {}
func g() { var n = 1; n = 3; h { print(n) } }
//# capture of a value
func h(_ f: @escaping @Sendable () -> Void) {}
func g() { let n = 1; h { print(n) } }
//# capture of a parameter without the bound
func h(_ f: @escaping @Sendable () -> Void) {}
func g<T>(_ t: T) { h { print(t) } }
//# task with a class
class C { var n = 1 }
func g(_ c: C) { Task { c.n = 2 } }
//# task with a var
func g() { var n = 1; Task { n = 2 }; n = 3 }
//# detached task with a class
class C { var n = 1 }
func g(_ c: C) { Task.detached { c.n = 2 }; c.n = 3 }
//# value of a task
class C { var n = 1 }
func g() async -> C { await Task { C() }.value }
//# stream of a class
class C {}
func g() { let s = AsyncStream<C> { $0.yield(C()); $0.finish() }; _ = s }
//# continuation of a class
class C {}
func g() async -> C { await withCheckedContinuation { $0.resume(returning: C()) } }
//# task group of a class
class C {}
func g() async { await withTaskGroup(of: C.self) { $0.addTask { C() } } }
//# global var
var n = 1
struct S { static var n = 1 }
//# global let of a class
class C { var n = 1 }
let c = C()
struct S { static let c = C() }
//# actor takes a class
class C { var n = 1 }
actor A { var c: C?; func set(_ c: C) { self.c = c } }
func g(_ a: A, _ c: C) async { await a.set(c); c.n = 2 }
//# actor gives a class
class C { var n = 1 }
actor A { let c = C(); func get() -> C { c } }
func g(_ a: A) async { _ = await a.get() }
//# key path with a class subscript
class C: Hashable { static func == (a: C, b: C) -> Bool { a === b }; func hash(into h: inout Hasher) {} }
struct S { subscript(c: C) -> Int { 1 } }
func g(_ c: C) { let p: KeyPath<S, Int> & Sendable = \.[c]; _ = p }
//# set of a class
class C: Hashable { static func == (a: C, b: C) -> Bool { a === b }; func hash(into h: inout Hasher) {} }
func f<T: Sendable>(_ t: T) {}
func g(_ c: Set<C>) { f(c) }
//# conformance under a condition
class C {}
struct Box<T> { var t: T }
extension Box: Sendable where T: Sendable {}
func f<T: Sendable>(_ t: T) {}
func g(_ c: Box<C>) { f(c) }
//# public struct
public struct V { var n = 1 }
func f<T: Sendable>(_ t: T) {}
func g(_ v: V) { f(v) }
//# unavailable
struct V { var n = 1 }
@available(*, unavailable) extension V: Sendable {}
func f<T: Sendable>(_ t: T) {}
func g(_ v: V) { f(v) }
//# optional
class C {}
func f<T: Sendable>(_ t: T?) {}
func g(_ v: C?) { f(v) }
//# result
class C {}
func f<T: Sendable>(_ t: T) {}
func g(_ v: Result<C, any Error>) { f(v) }
//# opaque result
class C {}
func g() -> some Sendable { C() }
//# overload against an optional
class C {}
func f<T: Sendable>(_ t: T) -> Int { 1 }
func f(_ t: C?) -> String { "" }
func g(_ c: C) { let a = f(c); let b: String = a; _ = b }
//# overload against an optional, the other
class C {}
func f<T: Sendable>(_ t: T) -> Int { 1 }
func f(_ t: C?) -> String { "" }
func g(_ c: C) { let a = f(c); let b: Int = a; _ = b }
//# overload against Any
class C {}
func f<T: Sendable>(_ t: T) -> Int { 1 }
func f(_ t: Any) -> String { "" }
func g(_ c: C) { let a = f(c); let b: String = a; _ = b }
//# overload against a disfavored one
class C {}
func f<T: Sendable>(_ t: T) -> Int { 1 }
@_disfavoredOverload func f<T>(_ t: T) -> String { "" }
func g(_ c: C) { let a = f(c); let b: String = a; _ = b }
//# overload against a disfavored one, the other
class C {}
func f<T: Sendable>(_ t: T) -> Int { 1 }
@_disfavoredOverload func f<T>(_ t: T) -> String { "" }
func g(_ c: C) { let a = f(c); let b: Int = a; _ = b }
//# overload of boxes, the other
class C {}
func f(_ t: any Sendable) -> Int { 1 }
func f(_ t: Any) -> String { "" }
func g(_ c: C) { let a = f(c); let b: Int = a; _ = b }
//# overload of a Sendable function
func f(_ t: @escaping @Sendable () -> Void) -> Int { 1 }
func f(_ t: @escaping () -> Void) -> String { "" }
func g(_ c: @escaping () -> Void) { let a = f(c); let b: String = a; _ = b }
//# member under a condition of Sendable
class C {}
struct Box<T> { var t: T }
extension Box where T: Sendable { func h() -> Int { 1 } }
extension Box { func h() -> String { "" } }
func g(_ c: Box<C>) { let a = c.h(); let b: String = a; _ = b }
//# conformance under a condition of Sendable
class C {}
protocol P {}
struct Box<T> { var t: T }
extension Box: P where T: Sendable {}
func f<T: P>(_ t: T) {}
func g(_ c: Box<C>) { f(c) }
//# box under a condition of Sendable
class C {}
protocol P { func m() }
struct Box<T> { var t: T }
extension Box: P where T: Sendable { func m() {} }
func g(_ c: Box<C>) { let p: any P = c; p.m() }
//# conditional cast to a conformance under a condition of Sendable
class C {}
protocol P {}
struct Box<T> { var t: T }
extension Box: P where T: Sendable {}
func g(_ c: Box<C>) -> Bool { c is any P }
//# own protocol named Sendable
class C {}
protocol Sendable {}
func f<T: Sendable>(_ t: T) {}
func g(_ c: C) { f(c) }
//# type stated as not Sendable
struct V {}
@available(*, unavailable) extension V: Sendable {}
func g(_ v: V) { let a: any Sendable = v; _ = a }
//# error of a throwing function
class C {}
struct E: Error { var c: C }
func f() throws(E) {}
func g() { do { try f() } catch { let a: any Sendable = error; _ = a } }
//# public enum
public enum V { case a }
func f<T: Sendable>(_ t: T) {}
func g(_ v: V) { f(v) }
//# public frozen struct
@frozen public struct V { var n = 1 }
func f<T: Sendable>(_ t: T) {}
func g(_ v: V) { f(v) }
//# public struct in an internal one
struct O { public struct V { var n = 1 } }
func f<T: Sendable>(_ t: T) {}
func g(_ v: O.V) { f(v) }
//# public struct in a public one
public struct O { public struct V { var n = 1 } }
func f<T: Sendable>(_ t: T) {}
func g(_ v: O.V) { f(v) }
//# internal struct in a public one
public struct O { struct V { var n = 1 } }
func f<T: Sendable>(_ t: T) {}
func g(_ v: O.V) { f(v) }
//# struct with a public one
public struct V { var n = 1 }
struct W { var v: V }
func f<T: Sendable>(_ t: T) {}
func g(_ v: W) { f(v) }
//# public actor
public actor V {}
func f<T: Sendable>(_ t: T) {}
func g(_ v: V) { f(v) }
//# usable from inline
@usableFromInline struct V { var n = 1 }
func f<T: Sendable>(_ t: T) {}
func g(_ v: V) { f(v) }
//# class of an actor
@MainActor class V { var n = 1 }
func f<T: Sendable>(_ t: T) {}
func g(_ v: V) { f(v) }
//# subclass of a class of an actor
@MainActor class V { var n = 1 }
class W: V {}
func f<T: Sendable>(_ t: T) {}
func g(_ v: W) { f(v) }
//# unavailable conformance to another protocol
struct V {}
protocol P {}
@available(*, unavailable) extension V: P {}
func f<T: P>(_ t: T) {}
func g(_ v: V) { f(v) }
//# overload of boxes with a value
func f(_ t: any Sendable) -> Int { 1 }
func f(_ t: Any) -> String { "" }
func g(_ c: Int) { let a = f(c); let b: Int = a; _ = b }
//# overload of a composition with Sendable
protocol P {}
class C: P {}
func f(_ t: any P & Sendable) -> Int { 1 }
func f(_ t: any P) -> String { "" }
func g(_ c: C) { let a = f(c); let b: String = a; _ = b }

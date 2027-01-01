#!/usr/bin/env python3
"""
Differential test harness for Wave-12A:
  1. Dictionary<K, V>: [String: Int], [String: String], [String: Bool],
     [String: Double], [Int: Int], [Int: String]
     (literal init, subscript get/set/nil-remove, count, isEmpty, contains, CoW)
  2. Set<T>: Set<Int>, Set<String>
     (literal init, insert, contains, remove, count, isEmpty, union, intersection, CoW)
  3. Result<Success, Failure>: Result<Int, MyError>, Result<String, MyError>
     (exact Swift 6.4.4 layout & runtime metadata, .success/.failure,
      switch extraction, .get() throwing via x21 swifterror ABI)
  4. General multi-parameter generic monomorphizer:
     - struct Pair<A, B> (Pair_IS, Pair_DB, Pair_SS)
     - enum Either<L, R> (Either_IS, Either_ID, Either_BI)
     - transform<A, B>(_ a: A, _ f: (A) -> B) -> B (C-thunk & Swift x20 closure ABI)
     - maxOf<T: Comparable>(_ a: T, _ b: T) -> T (Int, Double w/ NaN, String)
     - isEqual<T: Equatable>(_ a: T, _ b: T) -> Bool (Int, Double w/ NaN, Bool, String)

Verifies:
  - -std=c11 -O2 -Wall -Wextra -Werror (0 warnings)
  - 100% differential parity vs xcrun swift-frontend (including 500-iter ARC stress)
  - leaks -atExit: 0 leaks for 0 total leaked bytes
  - rapid-ld + dyld_info -validate_only: 0 errors (macOS + iOS Simulator)
  - Compile-time speedup vs swift-frontend
"""
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")
TESTS = os.path.join(ROOT, "tests")
OUT = os.path.join(TESTS, "_wave12a_out")
os.makedirs(OUT, exist_ok=True)

# Stock Swift module exporting the exact same types & C-ABI symbols as test_wave12a.c
MOD_SWIFT = r'''
public enum MyError: Error, Equatable, Hashable {
    case notFound
    case badValue(Int)
    case msg(String)
}

public struct Pair_IS: Equatable, Hashable {
    public var first: Int
    public var second: String
}

public struct Pair_DB: Equatable, Hashable {
    public var first: Double
    public var second: Bool
}

public struct Pair_SS: Equatable, Hashable {
    public var first: String
    public var second: String
}

public enum Either_IS: Equatable, Hashable {
    case left(Int)
    case right(String)
}

public enum Either_ID: Equatable, Hashable {
    case left(Int)
    case right(Double)
}

public enum Either_BI: Equatable, Hashable {
    case left(Bool)
    case right(Int)
}

@_silgen_name("swift_bridgeObjectRetain")  private func _boRetain(_ p: UnsafeMutableRawPointer?) -> UnsafeMutableRawPointer?
@_silgen_name("swift_bridgeObjectRelease") private func _boRelease(_ p: UnsafeMutableRawPointer?)

// --- Dictionary<K, V> reference exports ---
private func makeDict<K: Hashable, V>(_ kp: UnsafeRawPointer?, _ vp: UnsafeRawPointer?, _ n: Int, _ k: K.Type, _ v: V.Type) -> UnsafeMutableRawPointer {
    var d: [K: V] = [:]
    if n > 0, let kp = kp, let vp = vp {
        let ks = kp.assumingMemoryBound(to: K.self)
        let vs = vp.assumingMemoryBound(to: V.self)
        for i in 0..<n { d[ks[i]] = vs[i] }
    }
    let raw = unsafeBitCast(d, to: UnsafeMutableRawPointer.self)
    return _boRetain(raw)!
}
private func dictMeta<K: Hashable, V>(_ k: K.Type, _ v: V.Type) -> UnsafeRawPointer {
    unsafeBitCast([K: V].self as Any.Type, to: UnsafeRawPointer.self)
}
private func dictEmpty<K: Hashable, V>(_ k: K.Type, _ v: V.Type) -> UnsafeMutableRawPointer {
    let d: [K: V] = [:]
    return _boRetain(unsafeBitCast(d, to: UnsafeMutableRawPointer.self))!
}
private func dictGet<K: Hashable, V>(_ dptr: UnsafeMutableRawPointer, _ kp: UnsafeRawPointer, _ out: UnsafeMutableRawPointer, _ k: K.Type, _ v: V.Type) {
    let d: [K: V] = unsafeBitCast(dptr, to: [K: V].self)
    let key = kp.assumingMemoryBound(to: K.self).pointee
    out.assumingMemoryBound(to: V?.self).initialize(to: d[key])
}
private func dictSetExact<K: Hashable, V>(_ dinout: UnsafeMutableRawPointer, _ kp: UnsafeRawPointer, _ ovp: UnsafeRawPointer, _ k: K.Type, _ v: V.Type) {
    let key = kp.assumingMemoryBound(to: K.self).pointee
    let val = ovp.assumingMemoryBound(to: V?.self).pointee
    dinout.assumingMemoryBound(to: [K: V].self).pointee[key] = val
}
private func dictCount<K: Hashable, V>(_ dptr: UnsafeRawPointer, _ k: K.Type, _ v: V.Type) -> Int {
    unsafeBitCast(dptr, to: [K: V].self).count
}
private func dictIsEmpty<K: Hashable, V>(_ dptr: UnsafeRawPointer, _ k: K.Type, _ v: V.Type) -> Bool {
    unsafeBitCast(dptr, to: [K: V].self).isEmpty
}
private func dictContains<K: Hashable, V>(_ dptr: UnsafeRawPointer, _ kp: UnsafeRawPointer, _ k: K.Type, _ v: V.Type) -> Bool {
    let d: [K: V] = unsafeBitCast(dptr, to: [K: V].self)
    return d[kp.assumingMemoryBound(to: K.self).pointee] != nil
}
private func releaseDict<K: Hashable, V>(_ dptr: UnsafeMutableRawPointer, _ k: K.Type, _ v: V.Type) {
    _boRelease(dptr)
}

// [String: Int]
@_cdecl("w12a_dsi_meta")     public func w12a_dsi_meta() -> UnsafeRawPointer { dictMeta(String.self, Int.self) }
@_cdecl("w12a_dsi_empty")    public func w12a_dsi_empty() -> UnsafeMutableRawPointer { dictEmpty(String.self, Int.self) }
@_cdecl("w12a_dsi_lit")      public func w12a_dsi_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer { makeDict(k, v, n, String.self, Int.self) }
@_cdecl("w12a_dsi_get")      public func w12a_dsi_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer) { dictGet(d, k, o, String.self, Int.self) }
@_cdecl("w12a_dsi_set")      public func w12a_dsi_set(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer) { dictSetExact(d, k, v, String.self, Int.self) }
@_cdecl("w12a_dsi_count")    public func w12a_dsi_count(_ d: UnsafeRawPointer) -> Int { dictCount(d, String.self, Int.self) }
@_cdecl("w12a_dsi_is_empty") public func w12a_dsi_is_empty(_ d: UnsafeRawPointer) -> Bool { dictIsEmpty(d, String.self, Int.self) }
@_cdecl("w12a_dsi_contains") public func w12a_dsi_contains(_ d: UnsafeRawPointer, _ k: UnsafeRawPointer) -> Bool { dictContains(d, k, String.self, Int.self) }
@_cdecl("w12a_dsi_release")  public func w12a_dsi_release(_ d: UnsafeMutableRawPointer) { releaseDict(d, String.self, Int.self) }

// [String: String]
@_cdecl("w12a_dss_meta")     public func w12a_dss_meta() -> UnsafeRawPointer { dictMeta(String.self, String.self) }
@_cdecl("w12a_dss_empty")    public func w12a_dss_empty() -> UnsafeMutableRawPointer { dictEmpty(String.self, String.self) }
@_cdecl("w12a_dss_lit")      public func w12a_dss_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer { makeDict(k, v, n, String.self, String.self) }
@_cdecl("w12a_dss_get")      public func w12a_dss_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer) { dictGet(d, k, o, String.self, String.self) }
@_cdecl("w12a_dss_set")      public func w12a_dss_set(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer) { dictSetExact(d, k, v, String.self, String.self) }
@_cdecl("w12a_dss_count")    public func w12a_dss_count(_ d: UnsafeRawPointer) -> Int { dictCount(d, String.self, String.self) }
@_cdecl("w12a_dss_is_empty") public func w12a_dss_is_empty(_ d: UnsafeRawPointer) -> Bool { dictIsEmpty(d, String.self, String.self) }
@_cdecl("w12a_dss_contains") public func w12a_dss_contains(_ d: UnsafeRawPointer, _ k: UnsafeRawPointer) -> Bool { dictContains(d, k, String.self, String.self) }
@_cdecl("w12a_dss_release")  public func w12a_dss_release(_ d: UnsafeMutableRawPointer) { releaseDict(d, String.self, String.self) }

// [String: Bool]
@_cdecl("w12a_dsb_meta")     public func w12a_dsb_meta() -> UnsafeRawPointer { dictMeta(String.self, Bool.self) }
@_cdecl("w12a_dsb_empty")    public func w12a_dsb_empty() -> UnsafeMutableRawPointer { dictEmpty(String.self, Bool.self) }
@_cdecl("w12a_dsb_lit")      public func w12a_dsb_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer { makeDict(k, v, n, String.self, Bool.self) }
@_cdecl("w12a_dsb_get")      public func w12a_dsb_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer) { dictGet(d, k, o, String.self, Bool.self) }
@_cdecl("w12a_dsb_set")      public func w12a_dsb_set(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer) { dictSetExact(d, k, v, String.self, Bool.self) }
@_cdecl("w12a_dsb_count")    public func w12a_dsb_count(_ d: UnsafeRawPointer) -> Int { dictCount(d, String.self, Bool.self) }
@_cdecl("w12a_dsb_is_empty") public func w12a_dsb_is_empty(_ d: UnsafeRawPointer) -> Bool { dictIsEmpty(d, String.self, Bool.self) }
@_cdecl("w12a_dsb_contains") public func w12a_dsb_contains(_ d: UnsafeRawPointer, _ k: UnsafeRawPointer) -> Bool { dictContains(d, k, String.self, Bool.self) }
@_cdecl("w12a_dsb_release")  public func w12a_dsb_release(_ d: UnsafeMutableRawPointer) { releaseDict(d, String.self, Bool.self) }

// [String: Double]
@_cdecl("w12a_dsd_meta")     public func w12a_dsd_meta() -> UnsafeRawPointer { dictMeta(String.self, Double.self) }
@_cdecl("w12a_dsd_empty")    public func w12a_dsd_empty() -> UnsafeMutableRawPointer { dictEmpty(String.self, Double.self) }
@_cdecl("w12a_dsd_lit")      public func w12a_dsd_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer { makeDict(k, v, n, String.self, Double.self) }
@_cdecl("w12a_dsd_get")      public func w12a_dsd_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer) { dictGet(d, k, o, String.self, Double.self) }
@_cdecl("w12a_dsd_set")      public func w12a_dsd_set(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer) { dictSetExact(d, k, v, String.self, Double.self) }
@_cdecl("w12a_dsd_count")    public func w12a_dsd_count(_ d: UnsafeRawPointer) -> Int { dictCount(d, String.self, Double.self) }
@_cdecl("w12a_dsd_is_empty") public func w12a_dsd_is_empty(_ d: UnsafeRawPointer) -> Bool { dictIsEmpty(d, String.self, Double.self) }
@_cdecl("w12a_dsd_contains") public func w12a_dsd_contains(_ d: UnsafeRawPointer, _ k: UnsafeRawPointer) -> Bool { dictContains(d, k, String.self, Double.self) }
@_cdecl("w12a_dsd_release")  public func w12a_dsd_release(_ d: UnsafeMutableRawPointer) { releaseDict(d, String.self, Double.self) }

// [Int: Int]
@_cdecl("w12a_dii_meta")     public func w12a_dii_meta() -> UnsafeRawPointer { dictMeta(Int.self, Int.self) }
@_cdecl("w12a_dii_empty")    public func w12a_dii_empty() -> UnsafeMutableRawPointer { dictEmpty(Int.self, Int.self) }
@_cdecl("w12a_dii_lit")      public func w12a_dii_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer { makeDict(k, v, n, Int.self, Int.self) }
@_cdecl("w12a_dii_get")      public func w12a_dii_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer) { dictGet(d, k, o, Int.self, Int.self) }
@_cdecl("w12a_dii_set")      public func w12a_dii_set(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer) { dictSetExact(d, k, v, Int.self, Int.self) }
@_cdecl("w12a_dii_count")    public func w12a_dii_count(_ d: UnsafeRawPointer) -> Int { dictCount(d, Int.self, Int.self) }
@_cdecl("w12a_dii_is_empty") public func w12a_dii_is_empty(_ d: UnsafeRawPointer) -> Bool { dictIsEmpty(d, Int.self, Int.self) }
@_cdecl("w12a_dii_contains") public func w12a_dii_contains(_ d: UnsafeRawPointer, _ k: UnsafeRawPointer) -> Bool { dictContains(d, k, Int.self, Int.self) }
@_cdecl("w12a_dii_release")  public func w12a_dii_release(_ d: UnsafeMutableRawPointer) { releaseDict(d, Int.self, Int.self) }

// [Int: String]
@_cdecl("w12a_dis_meta")     public func w12a_dis_meta() -> UnsafeRawPointer { dictMeta(Int.self, String.self) }
@_cdecl("w12a_dis_empty")    public func w12a_dis_empty() -> UnsafeMutableRawPointer { dictEmpty(Int.self, String.self) }
@_cdecl("w12a_dis_lit")      public func w12a_dis_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer { makeDict(k, v, n, Int.self, String.self) }
@_cdecl("w12a_dis_get")      public func w12a_dis_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer) { dictGet(d, k, o, Int.self, String.self) }
@_cdecl("w12a_dis_set")      public func w12a_dis_set(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer) { dictSetExact(d, k, v, Int.self, String.self) }
@_cdecl("w12a_dis_count")    public func w12a_dis_count(_ d: UnsafeRawPointer) -> Int { dictCount(d, Int.self, String.self) }
@_cdecl("w12a_dis_is_empty") public func w12a_dis_is_empty(_ d: UnsafeRawPointer) -> Bool { dictIsEmpty(d, Int.self, String.self) }
@_cdecl("w12a_dis_contains") public func w12a_dis_contains(_ d: UnsafeRawPointer, _ k: UnsafeRawPointer) -> Bool { dictContains(d, k, Int.self, String.self) }
@_cdecl("w12a_dis_release")  public func w12a_dis_release(_ d: UnsafeMutableRawPointer) { releaseDict(d, Int.self, String.self) }

// --- Set<T> reference exports ---
private func setMeta<T: Hashable>(_ t: T.Type) -> UnsafeRawPointer {
    unsafeBitCast(Set<T>.self as Any.Type, to: UnsafeRawPointer.self)
}
private func setLit<T: Hashable>(_ ep: UnsafeRawPointer?, _ n: Int, _ t: T.Type) -> UnsafeMutableRawPointer {
    var s = Set<T>()
    if n > 0, let ep = ep {
        let es = ep.assumingMemoryBound(to: T.self)
        for i in 0..<n { s.insert(es[i]) }
    }
    return _boRetain(unsafeBitCast(s, to: UnsafeMutableRawPointer.self))!
}
private func setIns<T: Hashable>(_ sp: UnsafeMutableRawPointer, _ ep: UnsafeRawPointer, _ t: T.Type) -> Bool {
    sp.assumingMemoryBound(to: Set<T>.self).pointee.insert(ep.assumingMemoryBound(to: T.self).pointee).inserted
}
private func setHas<T: Hashable>(_ sptr: UnsafeRawPointer, _ ep: UnsafeRawPointer, _ t: T.Type) -> Bool {
    unsafeBitCast(sptr, to: Set<T>.self).contains(ep.assumingMemoryBound(to: T.self).pointee)
}
private func setRem<T: Hashable>(_ sp: UnsafeMutableRawPointer, _ ep: UnsafeRawPointer, _ out: UnsafeMutableRawPointer, _ t: T.Type) {
    out.assumingMemoryBound(to: T?.self).initialize(to: sp.assumingMemoryBound(to: Set<T>.self).pointee.remove(ep.assumingMemoryBound(to: T.self).pointee))
}
private func setUnion<T: Hashable>(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer, _ t: T.Type) -> UnsafeMutableRawPointer {
    let r = unsafeBitCast(a, to: Set<T>.self).union(unsafeBitCast(b, to: Set<T>.self))
    return _boRetain(unsafeBitCast(r, to: UnsafeMutableRawPointer.self))!
}
private func setInter<T: Hashable>(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer, _ t: T.Type) -> UnsafeMutableRawPointer {
    let r = unsafeBitCast(a, to: Set<T>.self).intersection(unsafeBitCast(b, to: Set<T>.self))
    return _boRetain(unsafeBitCast(r, to: UnsafeMutableRawPointer.self))!
}

@_cdecl("w12a_si_meta")         public func w12a_si_meta() -> UnsafeRawPointer { setMeta(Int.self) }
@_cdecl("w12a_si_lit")          public func w12a_si_lit(_ e: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer { setLit(e, n, Int.self) }
@_cdecl("w12a_si_insert")       public func w12a_si_insert(_ s: UnsafeMutableRawPointer, _ e: UnsafeRawPointer) -> Bool { setIns(s, e, Int.self) }
@_cdecl("w12a_si_contains")     public func w12a_si_contains(_ s: UnsafeRawPointer, _ e: UnsafeRawPointer) -> Bool { setHas(s, e, Int.self) }
@_cdecl("w12a_si_remove")       public func w12a_si_remove(_ s: UnsafeMutableRawPointer, _ e: UnsafeRawPointer, _ o: UnsafeMutableRawPointer) { setRem(s, e, o, Int.self) }
@_cdecl("w12a_si_count")        public func w12a_si_count(_ s: UnsafeRawPointer) -> Int { unsafeBitCast(s, to: Set<Int>.self).count }
@_cdecl("w12a_si_is_empty")     public func w12a_si_is_empty(_ s: UnsafeRawPointer) -> Bool { unsafeBitCast(s, to: Set<Int>.self).isEmpty }
@_cdecl("w12a_si_union")        public func w12a_si_union(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> UnsafeMutableRawPointer { setUnion(a, b, Int.self) }
@_cdecl("w12a_si_intersection") public func w12a_si_intersection(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> UnsafeMutableRawPointer { setInter(a, b, Int.self) }
@_cdecl("w12a_si_release")      public func w12a_si_release(_ s: UnsafeMutableRawPointer) { _boRelease(s) }

@_cdecl("w12a_ss_meta")         public func w12a_ss_meta() -> UnsafeRawPointer { setMeta(String.self) }
@_cdecl("w12a_ss_lit")          public func w12a_ss_lit(_ e: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer { setLit(e, n, String.self) }
@_cdecl("w12a_ss_insert")       public func w12a_ss_insert(_ s: UnsafeMutableRawPointer, _ e: UnsafeRawPointer) -> Bool { setIns(s, e, String.self) }
@_cdecl("w12a_ss_contains")     public func w12a_ss_contains(_ s: UnsafeRawPointer, _ e: UnsafeRawPointer) -> Bool { setHas(s, e, String.self) }
@_cdecl("w12a_ss_remove")       public func w12a_ss_remove(_ s: UnsafeMutableRawPointer, _ e: UnsafeRawPointer, _ o: UnsafeMutableRawPointer) { setRem(s, e, o, String.self) }
@_cdecl("w12a_ss_count")        public func w12a_ss_count(_ s: UnsafeRawPointer) -> Int { unsafeBitCast(s, to: Set<String>.self).count }
@_cdecl("w12a_ss_is_empty")     public func w12a_ss_is_empty(_ s: UnsafeRawPointer) -> Bool { unsafeBitCast(s, to: Set<String>.self).isEmpty }
@_cdecl("w12a_ss_union")        public func w12a_ss_union(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> UnsafeMutableRawPointer { setUnion(a, b, String.self) }
@_cdecl("w12a_ss_intersection") public func w12a_ss_intersection(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> UnsafeMutableRawPointer { setInter(a, b, String.self) }
@_cdecl("w12a_ss_release")      public func w12a_ss_release(_ s: UnsafeMutableRawPointer) { _boRelease(s) }

// --- Result<S, MyError> reference exports ---
@_cdecl("w12a_res_i_meta") public func w12a_res_i_meta() -> UnsafeRawPointer { unsafeBitCast(Result<Int, MyError>.self as Any.Type, to: UnsafeRawPointer.self) }
@_cdecl("w12a_res_i_success") public func w12a_res_i_success(_ ok: UnsafeRawPointer, _ out: UnsafeMutableRawPointer) {
    out.assumingMemoryBound(to: Result<Int, MyError>.self).initialize(to: .success(ok.assumingMemoryBound(to: Int.self).pointee))
}
@_cdecl("w12a_res_i_failure") public func w12a_res_i_failure(_ e: UnsafeRawPointer, _ out: UnsafeMutableRawPointer) {
    out.assumingMemoryBound(to: Result<Int, MyError>.self).initialize(to: .failure(e.assumingMemoryBound(to: MyError.self).pointee))
}
@_cdecl("w12a_res_i_tag") public func w12a_res_i_tag(_ r: UnsafeRawPointer) -> UInt32 {
    switch r.assumingMemoryBound(to: Result<Int, MyError>.self).pointee { case .success: return 0; case .failure: return 1 }
}
@_cdecl("w12a_res_i_match") public func w12a_res_i_match(_ r: UnsafeRawPointer, _ ok: UnsafeMutableRawPointer?, _ er: UnsafeMutableRawPointer?) -> UInt32 {
    switch r.assumingMemoryBound(to: Result<Int, MyError>.self).pointee {
    case .success(let v): ok?.assumingMemoryBound(to: Int.self).initialize(to: v); return 0
    case .failure(let e): er?.assumingMemoryBound(to: MyError.self).initialize(to: e); return 1
    }
}
@_cdecl("w12a_res_i_destroy") public func w12a_res_i_destroy(_ r: UnsafeMutableRawPointer) {
    r.assumingMemoryBound(to: Result<Int, MyError>.self).deinitialize(count: 1)
}
@_cdecl("w12a_res_i_get_c") public func w12a_res_i_get_c(_ r: UnsafeRawPointer, _ out: UnsafeMutableRawPointer, _ outErr: UnsafeMutableRawPointer) {
    do {
        let v = try r.assumingMemoryBound(to: Result<Int, MyError>.self).pointee.get()
        out.assumingMemoryBound(to: Int.self).initialize(to: v)
        outErr.assumingMemoryBound(to: (any Error)?.self).initialize(to: nil)
    } catch {
        outErr.assumingMemoryBound(to: (any Error)?.self).initialize(to: error)
    }
}

@_cdecl("w12a_res_s_meta") public func w12a_res_s_meta() -> UnsafeRawPointer { unsafeBitCast(Result<String, MyError>.self as Any.Type, to: UnsafeRawPointer.self) }
@_cdecl("w12a_res_s_success") public func w12a_res_s_success(_ ok: UnsafeRawPointer, _ out: UnsafeMutableRawPointer) {
    out.assumingMemoryBound(to: Result<String, MyError>.self).initialize(to: .success(ok.assumingMemoryBound(to: String.self).pointee))
}
@_cdecl("w12a_res_s_failure") public func w12a_res_s_failure(_ e: UnsafeRawPointer, _ out: UnsafeMutableRawPointer) {
    out.assumingMemoryBound(to: Result<String, MyError>.self).initialize(to: .failure(e.assumingMemoryBound(to: MyError.self).pointee))
}
@_cdecl("w12a_res_s_tag") public func w12a_res_s_tag(_ r: UnsafeRawPointer) -> UInt32 {
    switch r.assumingMemoryBound(to: Result<String, MyError>.self).pointee { case .success: return 0; case .failure: return 1 }
}
@_cdecl("w12a_res_s_match") public func w12a_res_s_match(_ r: UnsafeRawPointer, _ ok: UnsafeMutableRawPointer?, _ er: UnsafeMutableRawPointer?) -> UInt32 {
    switch r.assumingMemoryBound(to: Result<String, MyError>.self).pointee {
    case .success(let v): ok?.assumingMemoryBound(to: String.self).initialize(to: v); return 0
    case .failure(let e): er?.assumingMemoryBound(to: MyError.self).initialize(to: e); return 1
    }
}
@_cdecl("w12a_res_s_destroy") public func w12a_res_s_destroy(_ r: UnsafeMutableRawPointer) {
    r.assumingMemoryBound(to: Result<String, MyError>.self).deinitialize(count: 1)
}
@_cdecl("w12a_res_s_get_c") public func w12a_res_s_get_c(_ r: UnsafeRawPointer, _ out: UnsafeMutableRawPointer, _ outErr: UnsafeMutableRawPointer) {
    do {
        let v = try r.assumingMemoryBound(to: Result<String, MyError>.self).pointee.get()
        out.assumingMemoryBound(to: String.self).initialize(to: v)
        outErr.assumingMemoryBound(to: (any Error)?.self).initialize(to: nil)
    } catch {
        outErr.assumingMemoryBound(to: (any Error)?.self).initialize(to: error)
    }
}

@_cdecl("w12a_error_release") public func w12a_error_release(_ e: UnsafeMutableRawPointer) {
    let _ = Unmanaged<AnyObject>.fromOpaque(e).takeRetainedValue()
}

// --- Generic function reference exports ---
public typealias W12AThunk = @convention(c) (UnsafeMutableRawPointer, UnsafeRawPointer, UnsafeMutableRawPointer?) -> Void
@_cdecl("w12a_transform_is") public func w12a_transform_is(_ a: UnsafeRawPointer, _ f: W12AThunk, _ ctx: UnsafeMutableRawPointer?, _ out: UnsafeMutableRawPointer) { f(out, a, ctx) }
@_cdecl("w12a_transform_si") public func w12a_transform_si(_ a: UnsafeRawPointer, _ f: W12AThunk, _ ctx: UnsafeMutableRawPointer?, _ out: UnsafeMutableRawPointer) { f(out, a, ctx) }
@_cdecl("w12a_transform_db") public func w12a_transform_db(_ a: UnsafeRawPointer, _ f: W12AThunk, _ ctx: UnsafeMutableRawPointer?, _ out: UnsafeMutableRawPointer) { f(out, a, ctx) }

@_cdecl("w12a_max_i") public func w12a_max_i(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer, _ out: UnsafeMutableRawPointer) {
    let av = a.assumingMemoryBound(to: Int.self).pointee, bv = b.assumingMemoryBound(to: Int.self).pointee
    out.assumingMemoryBound(to: Int.self).initialize(to: av < bv ? bv : av)
}
@_cdecl("w12a_max_d") public func w12a_max_d(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer, _ out: UnsafeMutableRawPointer) {
    let av = a.assumingMemoryBound(to: Double.self).pointee, bv = b.assumingMemoryBound(to: Double.self).pointee
    out.assumingMemoryBound(to: Double.self).initialize(to: av < bv ? bv : av)
}
@_cdecl("w12a_max_s") public func w12a_max_s(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer, _ out: UnsafeMutableRawPointer) {
    let av = a.assumingMemoryBound(to: String.self).pointee, bv = b.assumingMemoryBound(to: String.self).pointee
    out.assumingMemoryBound(to: String.self).initialize(to: av < bv ? bv : av)
}

@_cdecl("w12a_eq_i") public func w12a_eq_i(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> Bool {
    a.assumingMemoryBound(to: Int.self).pointee == b.assumingMemoryBound(to: Int.self).pointee
}
@_cdecl("w12a_eq_d") public func w12a_eq_d(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> Bool {
    a.assumingMemoryBound(to: Double.self).pointee == b.assumingMemoryBound(to: Double.self).pointee
}
@_cdecl("w12a_eq_b") public func w12a_eq_b(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> Bool {
    a.assumingMemoryBound(to: Bool.self).pointee == b.assumingMemoryBound(to: Bool.self).pointee
}
@_cdecl("w12a_eq_s") public func w12a_eq_s(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> Bool {
    a.assumingMemoryBound(to: String.self).pointee == b.assumingMemoryBound(to: String.self).pointee
}
'''

DRIVER_SWIFT = r'''
import Wave12AMod

@_silgen_name("w12a_dsi_meta")     func dsi_meta() -> UnsafeRawPointer
@_silgen_name("w12a_dsi_empty")    func dsi_empty() -> UnsafeMutableRawPointer
@_silgen_name("w12a_dsi_lit")      func dsi_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer
@_silgen_name("w12a_dsi_get")      func dsi_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer)
@_silgen_name("w12a_dsi_set")      func dsi_set(_ d: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer)
@_silgen_name("w12a_dsi_count")    func dsi_count(_ d: UnsafeRawPointer) -> Int
@_silgen_name("w12a_dsi_is_empty") func dsi_empty_q(_ d: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_dsi_contains") func dsi_has(_ d: UnsafeRawPointer, _ k: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_dsi_release")  func dsi_rel(_ d: UnsafeMutableRawPointer)

@_silgen_name("w12a_dss_lit")      func dss_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer
@_silgen_name("w12a_dss_get")      func dss_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer)
@_silgen_name("w12a_dss_set")      func dss_set(_ d: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer)
@_silgen_name("w12a_dss_count")    func dss_count(_ d: UnsafeRawPointer) -> Int
@_silgen_name("w12a_dss_contains") func dss_has(_ d: UnsafeRawPointer, _ k: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_dss_release")  func dss_rel(_ d: UnsafeMutableRawPointer)

@_silgen_name("w12a_dsb_lit")      func dsb_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer
@_silgen_name("w12a_dsb_get")      func dsb_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer)
@_silgen_name("w12a_dsb_set")      func dsb_set(_ d: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer)
@_silgen_name("w12a_dsb_count")    func dsb_count(_ d: UnsafeRawPointer) -> Int
@_silgen_name("w12a_dsb_release")  func dsb_rel(_ d: UnsafeMutableRawPointer)

@_silgen_name("w12a_dsd_lit")      func dsd_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer
@_silgen_name("w12a_dsd_get")      func dsd_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer)
@_silgen_name("w12a_dsd_set")      func dsd_set(_ d: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer)
@_silgen_name("w12a_dsd_count")    func dsd_count(_ d: UnsafeRawPointer) -> Int
@_silgen_name("w12a_dsd_release")  func dsd_rel(_ d: UnsafeMutableRawPointer)

@_silgen_name("w12a_dii_lit")      func dii_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer
@_silgen_name("w12a_dii_get")      func dii_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer)
@_silgen_name("w12a_dii_set")      func dii_set(_ d: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer)
@_silgen_name("w12a_dii_count")    func dii_count(_ d: UnsafeRawPointer) -> Int
@_silgen_name("w12a_dii_release")  func dii_rel(_ d: UnsafeMutableRawPointer)

@_silgen_name("w12a_dis_lit")      func dis_lit(_ k: UnsafeRawPointer?, _ v: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer
@_silgen_name("w12a_dis_get")      func dis_get(_ d: UnsafeMutableRawPointer, _ k: UnsafeRawPointer, _ o: UnsafeMutableRawPointer)
@_silgen_name("w12a_dis_set")      func dis_set(_ d: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ k: UnsafeRawPointer, _ v: UnsafeRawPointer)
@_silgen_name("w12a_dis_count")    func dis_count(_ d: UnsafeRawPointer) -> Int
@_silgen_name("w12a_dis_contains") func dis_has(_ d: UnsafeRawPointer, _ k: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_dis_release")  func dis_rel(_ d: UnsafeMutableRawPointer)

@_silgen_name("w12a_si_meta")         func si_meta() -> UnsafeRawPointer
@_silgen_name("w12a_si_lit")          func si_lit(_ e: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer
@_silgen_name("w12a_si_insert")       func si_ins(_ s: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ e: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_si_contains")     func si_has(_ s: UnsafeRawPointer, _ e: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_si_remove")       func si_rem(_ s: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ e: UnsafeRawPointer, _ o: UnsafeMutableRawPointer)
@_silgen_name("w12a_si_count")        func si_count(_ s: UnsafeRawPointer) -> Int
@_silgen_name("w12a_si_is_empty")     func si_empty_q(_ s: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_si_union")        func si_union(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> UnsafeMutableRawPointer
@_silgen_name("w12a_si_intersection") func si_inter(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> UnsafeMutableRawPointer
@_silgen_name("w12a_si_release")      func si_rel(_ s: UnsafeMutableRawPointer)

@_silgen_name("w12a_ss_lit")          func ss_lit(_ e: UnsafeRawPointer?, _ n: Int) -> UnsafeMutableRawPointer
@_silgen_name("w12a_ss_insert")       func ss_ins(_ s: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ e: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_ss_contains")     func ss_has(_ s: UnsafeRawPointer, _ e: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_ss_remove")       func ss_rem(_ s: UnsafeMutablePointer<UnsafeMutableRawPointer?>, _ e: UnsafeRawPointer, _ o: UnsafeMutableRawPointer)
@_silgen_name("w12a_ss_count")        func ss_count(_ s: UnsafeRawPointer) -> Int
@_silgen_name("w12a_ss_is_empty")     func ss_empty_q(_ s: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_ss_union")        func ss_union(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> UnsafeMutableRawPointer
@_silgen_name("w12a_ss_intersection") func ss_inter(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> UnsafeMutableRawPointer
@_silgen_name("w12a_ss_release")      func ss_rel(_ s: UnsafeMutableRawPointer)

@_silgen_name("w12a_res_i_meta")    func ri_meta() -> UnsafeRawPointer
@_silgen_name("w12a_res_i_success") func ri_ok(_ ok: UnsafeRawPointer, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_res_i_failure") func ri_err(_ e: UnsafeRawPointer, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_res_i_tag")     func ri_tag(_ r: UnsafeRawPointer) -> UInt32
@_silgen_name("w12a_res_i_match")   func ri_match(_ r: UnsafeRawPointer, _ ok: UnsafeMutableRawPointer?, _ er: UnsafeMutableRawPointer?) -> UInt32
@_silgen_name("w12a_res_i_destroy") func ri_destroy(_ r: UnsafeMutableRawPointer)
@_silgen_name("w12a_res_i_get_c")   func ri_get_c(_ r: UnsafeRawPointer, _ out: UnsafeMutableRawPointer, _ err: UnsafeMutableRawPointer)

@_silgen_name("w12a_res_s_meta")    func rs_meta() -> UnsafeRawPointer
@_silgen_name("w12a_res_s_success") func rs_ok(_ ok: UnsafeRawPointer, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_res_s_failure") func rs_err(_ e: UnsafeRawPointer, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_res_s_tag")     func rs_tag(_ r: UnsafeRawPointer) -> UInt32
@_silgen_name("w12a_res_s_match")   func rs_match(_ r: UnsafeRawPointer, _ ok: UnsafeMutableRawPointer?, _ er: UnsafeMutableRawPointer?) -> UInt32
@_silgen_name("w12a_res_s_destroy") func rs_destroy(_ r: UnsafeMutableRawPointer)
@_silgen_name("w12a_res_s_get_c")   func rs_get_c(_ r: UnsafeRawPointer, _ out: UnsafeMutableRawPointer, _ err: UnsafeMutableRawPointer)
@_silgen_name("w12a_error_release") func err_release(_ e: UnsafeMutableRawPointer)

typealias W12AThunk = @convention(c) (UnsafeMutableRawPointer, UnsafeRawPointer, UnsafeMutableRawPointer?) -> Void
@_silgen_name("w12a_transform_is") func tr_is(_ a: UnsafeRawPointer, _ f: W12AThunk, _ ctx: UnsafeMutableRawPointer?, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_transform_si") func tr_si(_ a: UnsafeRawPointer, _ f: W12AThunk, _ ctx: UnsafeMutableRawPointer?, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_transform_db") func tr_db(_ a: UnsafeRawPointer, _ f: W12AThunk, _ ctx: UnsafeMutableRawPointer?, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_max_i") func max_i(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_max_d") func max_d(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_max_s") func max_s(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer, _ out: UnsafeMutableRawPointer)
@_silgen_name("w12a_eq_i") func eq_i(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_eq_d") func eq_d(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_eq_b") func eq_b(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> Bool
@_silgen_name("w12a_eq_s") func eq_s(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) -> Bool

@_silgen_name("swift_bridgeObjectRetain")  private func _boRetain(_ p: UnsafeMutableRawPointer?) -> UnsafeMutableRawPointer?
@_silgen_name("swift_errorRelease")        private func _errRel(_ p: UnsafeMutableRawPointer?)

// Mirror layouts for Pair/Either/MyError
enum M_MyError { case notFound; case badValue(Int); case msg(String) }
struct M_Pair_IS { var first: Int; var second: String }
struct M_Pair_DB { var first: Double; var second: Bool }
struct M_Pair_SS { var first: String; var second: String }
enum M_Either_IS { case left(Int); case right(String) }
enum M_Either_ID { case left(Int); case right(Double) }
enum M_Either_BI { case left(Bool); case right(Int) }

func longStr(_ tag: String, _ i: Int = 0) -> String { "long_heap_string_\(tag)_payload_\(i)_0123456789" }

func checkEqHash<T: Hashable>(_ label: String, _ a: T, _ b: T, _ c: T) {
    var copy = a
    copy = a
    var other = copy
    other = c
    other = b
    let optSome: T? = other
    let optNone: T? = nil
    let s: Set<T> = [a, b, c, a]
    print("\(label): eq=\(a==b),\(a==c),\(other==a) opt=\(optSome != nil),\(optNone == nil) hv=\(a.hashValue == b.hashValue) set=\(s.count),\(s.contains(b)),\(s.contains(c))")
}

func showLayout<T>(_ label: String, _ t: T.Type) {
    print("layout \(label): \(MemoryLayout<T>.size)/\(MemoryLayout<T>.alignment)/\(MemoryLayout<T>.stride)")
}

// =====================================================================
// 1. Dictionary<K, V> tests (6 specializations + CoW + 500-iter ARC stress)
// =====================================================================
do {
    // Metadata identity check
    let m1 = dsi_meta()
    let m2 = unsafeBitCast([String: Int].self as Any.Type, to: UnsafeRawPointer.self)
    print("dsi meta eq: \(m1 == m2)")

    let empty = dsi_empty()
    print("dsi empty: count=\(dsi_count(empty)) isEmpty=\(dsi_empty_q(empty))")
    dsi_rel(empty)

    var ks = ["alpha", longStr("k1"), "gamma"]
    var vs = [10, 20, 30]
    var d: UnsafeMutableRawPointer? = dsi_lit(&ks, &vs, 3)
    var dCopy = d!
    // Retain a second reference to test CoW!
    let _ = _boRetain(dCopy)
    var k2 = longStr("k1")
    var v2: Int? = 999
    dsi_set(&d, &k2, &v2)
    var kNew = longStr("k_new")
    var vNew: Int? = 777
    dsi_set(&d, &kNew, &vNew)
    var kDel = "alpha"
    var vNil: Int? = nil
    dsi_set(&d, &kDel, &vNil)

    var out: Int? = nil
    dsi_get(d!, &k2, &out)
    var outDel: Int? = nil
    dsi_get(d!, &kDel, &outDel)
    var outCopy: Int? = nil
    dsi_get(dCopy, &k2, &outCopy)
    print("dsi: count=\(dsi_count(d!)) empty=\(dsi_empty_q(d!)) hasK2=\(dsi_has(d!, &k2)) hasDel=\(dsi_has(d!, &kDel)) v2=\(out ?? -1) vDel=\(outDel ?? -1) cowOrig=\(outCopy ?? -1) cowCnt=\(dsi_count(dCopy))")
    dsi_rel(d!)
    dsi_rel(dCopy)

    // [String: String]
    var ssk = [longStr("sk1"), "sk2"]
    var ssv = [longStr("sv1"), longStr("sv2")]
    var dss: UnsafeMutableRawPointer? = dss_lit(&ssk, &ssv, 2)
    var sk3 = longStr("sk3")
    var sv3: String? = longStr("sv3")
    dss_set(&dss, &sk3, &sv3)
    var svNil: String? = nil
    dss_set(&dss, &ssk[0], &svNil)
    var os: String? = nil
    dss_get(dss!, &sk3, &os)
    var osMiss: String? = nil
    dss_get(dss!, &ssk[0], &osMiss)
    print("dss: count=\(dss_count(dss!)) has3=\(dss_has(dss!, &sk3)) has0=\(dss_has(dss!, &ssk[0])) v3=\(os ?? "NIL") v0=\(osMiss ?? "NIL")")
    dss_rel(dss!)

    // [String: Bool]
    var sbk = ["t", "f"]
    var sbv = [true, false]
    var dsb: UnsafeMutableRawPointer? = dsb_lit(&sbk, &sbv, 2)
    var ob: Bool? = nil
    dsb_get(dsb!, &sbk[0], &ob)
    var sbkMiss = "z"
    var obMiss: Bool? = nil
    dsb_get(dsb!, &sbkMiss, &obMiss)
    var bNil: Bool? = nil
    dsb_set(&dsb, &sbk[1], &bNil)
    print("dsb: count=\(dsb_count(dsb!)) t=\(String(describing: ob)) miss=\(String(describing: obMiss))")
    dsb_rel(dsb!)

    // [String: Double]
    var sdk = ["pi", "e"]
    var sdv = [3.14, 2.71]
    var dsd: UnsafeMutableRawPointer? = dsd_lit(&sdk, &sdv, 2)
    var od: Double? = nil
    dsd_get(dsd!, &sdk[0], &od)
    var sdUp: Double? = 6.28
    dsd_set(&dsd, &sdk[0], &sdUp)
    var od2: Double? = nil
    dsd_get(dsd!, &sdk[0], &od2)
    print("dsd: count=\(dsd_count(dsd!)) pi=\(od ?? 0) up=\(od2 ?? 0)")
    dsd_rel(dsd!)

    // [Int: Int]
    var iik = [1, 2, 3]
    var iiv = [100, 200, 300]
    var dii: UnsafeMutableRawPointer? = dii_lit(&iik, &iiv, 3)
    var oi: Int? = nil
    dii_get(dii!, &iik[1], &oi)
    var ik4 = 4; var iv4: Int? = 400
    dii_set(&dii, &ik4, &iv4)
    var ivNil: Int? = nil
    dii_set(&dii, &iik[0], &ivNil)
    print("dii: count=\(dii_count(dii!)) v2=\(oi ?? -1)")
    dii_rel(dii!)

    // [Int: String]
    var isk = [10, 20]
    var isv = [longStr("is1"), longStr("is2")]
    var dis: UnsafeMutableRawPointer? = dis_lit(&isk, &isv, 2)
    var ois: String? = nil
    dis_get(dis!, &isk[1], &ois)
    var isNil: String? = nil
    dis_set(&dis, &isk[0], &isNil)
    print("dis: count=\(dis_count(dis!)) has10=\(dis_has(dis!, &isk[0])) has20=\(dis_has(dis!, &isk[1])) v20=\(ois ?? "NIL")")
    dis_rel(dis!)

    // 500-iter ARC stress on [String: String]
    var stress: UnsafeMutableRawPointer? = dss_lit(nil, nil, 0)
    for i in 0..<500 {
        var k = longStr("sk", i % 17)
        var v: String? = longStr("sv", i)
        dss_set(&stress, &k, &v)
        if i % 3 == 0 {
            var dk = longStr("sk", (i + 5) % 17)
            var nv: String? = nil
            dss_set(&stress, &dk, &nv)
        }
        var gout: String? = nil
        dss_get(stress!, &k, &gout)
        _ = dss_has(stress!, &k)
    }
    print("dss stress count=\(dss_count(stress!))")
    dss_rel(stress!)
}

// =====================================================================
// 2. Set<T> tests (Set<Int>, Set<String> + CoW + 500-iter ARC stress)
// =====================================================================
do {
    print("si meta eq: \(si_meta() == unsafeBitCast(Set<Int>.self as Any.Type, to: UnsafeRawPointer.self))")

    var e1 = [1, 2, 3, 2, 1]
    var s1: UnsafeMutableRawPointer? = si_lit(&e1, 5)
    var x4 = 4, x2 = 2, x1 = 1
    let ins4 = si_ins(&s1, &x4)
    let ins2 = si_ins(&s1, &x2)
    var rem1: Int? = nil
    si_rem(&s1, &x1, &rem1)
    var rem99: Int? = nil; var x99 = 99
    si_rem(&s1, &x99, &rem99)
    var e2 = [3, 4, 5]
    let s2 = si_lit(&e2, 3)
    let su = si_union(s1!, s2)
    let si = si_inter(s1!, s2)
    print("si: cnt=\(si_count(s1!)) empty=\(si_empty_q(s1!)) ins=\(ins4),\(ins2) has2=\(si_has(s1!, &x2)) has1=\(si_has(s1!, &x1)) rem=\(rem1 ?? -1),\(rem99 ?? -1) u=\(si_count(su)) i=\(si_count(si))")
    si_rel(s1!); si_rel(s2); si_rel(su); si_rel(si)

    // Set<String>
    var se1 = [longStr("a"), longStr("b"), longStr("a")]
    var ss1: UnsafeMutableRawPointer? = ss_lit(&se1, 3)
    var sC = longStr("c")
    let sInsC = ss_ins(&ss1, &sC)
    let sInsA = ss_ins(&ss1, &se1[0])
    var sRem: String? = nil
    ss_rem(&ss1, &se1[0], &sRem)
    var se2 = [longStr("b"), longStr("d")]
    let ss2 = ss_lit(&se2, 2)
    let ssu = ss_union(ss1!, ss2)
    let ssi = ss_inter(ss1!, ss2)
    print("ss: cnt=\(ss_count(ss1!)) ins=\(sInsC),\(sInsA) hasB=\(ss_has(ss1!, &se1[1])) hasA=\(ss_has(ss1!, &se1[0])) rem=\(sRem ?? "NIL") u=\(ss_count(ssu)) i=\(ss_count(ssi))")
    ss_rel(ss1!); ss_rel(ss2); ss_rel(ssu); ss_rel(ssi)

    // 500-iter ARC stress on Set<String>
    var sStress: UnsafeMutableRawPointer? = ss_lit(nil, 0)
    for i in 0..<500 {
        var s = longStr("elem", i % 23)
        _ = ss_ins(&sStress, &s)
        _ = ss_has(sStress!, &s)
        if i % 4 == 0 {
            var rm = longStr("elem", (i + 7) % 23)
            var out: String? = nil
            ss_rem(&sStress, &rm, &out)
        }
    }
    let su2 = ss_union(sStress!, sStress!)
    let si2 = ss_inter(sStress!, sStress!)
    print("ss stress: cnt=\(ss_count(sStress!)) u=\(ss_count(su2)) i=\(ss_count(si2))")
    ss_rel(su2); ss_rel(si2); ss_rel(sStress!)
}

// =====================================================================
// 3. Result<Int, MyError> & Result<String, MyError>
// =====================================================================
do {
    let rmi1 = ri_meta()
    let rmi2 = unsafeBitCast(Result<Int, MyError>.self as Any.Type, to: UnsafeRawPointer.self)
    let rms1 = rs_meta()
    let rms2 = unsafeBitCast(Result<String, MyError>.self as Any.Type, to: UnsafeRawPointer.self)
    print("res meta eq: i=\(rmi1 == rmi2) s=\(rms1 == rms2)")

    // Result<Int, MyError> .success & .failure
    var vOk: Int = 42
    var rOkBuf = UnsafeMutableRawPointer.allocate(byteCount: 24, alignment: 8)
    ri_ok(&vOk, rOkBuf)
    var outOk: Int = 0
    let tOk = ri_match(rOkBuf, &outOk, nil)
    var gOk: Int = 0
    var gErr: (any Error)? = nil
    ri_get_c(rOkBuf, &gOk, &gErr)
    print("resI ok: tag=\(ri_tag(rOkBuf)) match=\(tOk):\(outOk) get=\(gOk) errNil=\(gErr == nil)")
    ri_destroy(rOkBuf)
    rOkBuf.deallocate()

    var eFail = M_MyError.badValue(77)
    var rErrBuf = UnsafeMutableRawPointer.allocate(byteCount: 24, alignment: 8)
    ri_err(&eFail, rErrBuf)
    var outErrBuf = UnsafeMutableRawPointer.allocate(byteCount: 24, alignment: 8)
    let tErr = ri_match(rErrBuf, nil, outErrBuf)
    let eOut = outErrBuf.assumingMemoryBound(to: MyError.self).move()
    outErrBuf.deallocate()
    var gDummy: Int = 0
    var gErr2: (any Error)? = nil
    ri_get_c(rErrBuf, &gDummy, &gErr2)
    let caughtDesc: String
    if let ev = gErr2 as? MyError {
        caughtDesc = "\(ev)"
    } else if let other = gErr2 {
        caughtDesc = "OTHER(\(other))"
    } else {
        caughtDesc = "NONE"
    }
    print("resI err: tag=\(ri_tag(rErrBuf)) match=\(tErr):\(eOut) caught=\(caughtDesc)")
    ri_destroy(rErrBuf)
    rErrBuf.deallocate()

    // Result<String, MyError> .success & .failure (heap strings!)
    var sOk = longStr("res_ok")
    var rsOkBuf = UnsafeMutableRawPointer.allocate(byteCount: 24, alignment: 8)
    rs_ok(&sOk, rsOkBuf)
    var rsOut = ""
    let stOk = rs_match(rsOkBuf, &rsOut, nil)
    var sgOutPtr = UnsafeMutableRawPointer.allocate(byteCount: 16, alignment: 8)
    var sgErr: (any Error)? = nil
    rs_get_c(rsOkBuf, sgOutPtr, &sgErr)
    let sgVal = sgOutPtr.assumingMemoryBound(to: String.self).move()
    sgOutPtr.deallocate()
    print("resS ok: tag=\(rs_tag(rsOkBuf)) match=\(stOk):\(rsOut) get=\(sgVal) errNil=\(sgErr == nil)")
    rs_destroy(rsOkBuf)
    rsOkBuf.deallocate()

    var seFail = M_MyError.msg(longStr("res_err_msg"))
    var rsErrBuf = UnsafeMutableRawPointer.allocate(byteCount: 24, alignment: 8)
    rs_err(&seFail, rsErrBuf)
    var seOutBuf = UnsafeMutableRawPointer.allocate(byteCount: 24, alignment: 8)
    let stErr = rs_match(rsErrBuf, nil, seOutBuf)
    let seOut = seOutBuf.assumingMemoryBound(to: MyError.self).move()
    seOutBuf.deallocate()
    var sgDummy = UnsafeMutableRawPointer.allocate(byteCount: 16, alignment: 8)
    var sgErr2: (any Error)? = nil
    rs_get_c(rsErrBuf, sgDummy, &sgErr2)
    sgDummy.deallocate()
    let sCaughtDesc: String
    if let ev = sgErr2 as? MyError {
        sCaughtDesc = "\(ev)"
    } else if let other = sgErr2 {
        sCaughtDesc = "OTHER(\(other))"
    } else {
        sCaughtDesc = "NONE"
    }
    print("resS err: tag=\(rs_tag(rsErrBuf)) match=\(stErr):\(seOut) caught=\(sCaughtDesc)")
    rs_destroy(rsErrBuf)
    rsErrBuf.deallocate()

    // 500-iter ARC stress on Result<String, MyError>
    for i in 0..<500 {
        let buf = UnsafeMutableRawPointer.allocate(byteCount: 24, alignment: 8)
        if i % 2 == 0 {
            var sv = longStr("r", i)
            rs_ok(&sv, buf)
            var out = UnsafeMutableRawPointer.allocate(byteCount: 16, alignment: 8)
            var er: (any Error)? = nil
            rs_get_c(buf, out, &er)
            _ = out.assumingMemoryBound(to: String.self).move()
            out.deallocate()
        } else {
            var ev = M_MyError.msg(longStr("e", i))
            rs_err(&ev, buf)
            var out = UnsafeMutableRawPointer.allocate(byteCount: 16, alignment: 8)
            var er: (any Error)? = nil
            rs_get_c(buf, out, &er)
            out.deallocate()
        }
        rs_destroy(buf)
        buf.deallocate()
    }
    print("resS stress: done")
}

// =====================================================================
// 4. Multi-parameter generic monomorphizer: Pair, Either, transform, maxOf, isEqual
// =====================================================================
do {
    showLayout("Pair_IS", Pair_IS.self)
    showLayout("Pair_DB", Pair_DB.self)
    showLayout("Pair_SS", Pair_SS.self)
    showLayout("Either_IS", Either_IS.self)
    showLayout("Either_ID", Either_ID.self)
    showLayout("Either_BI", Either_BI.self)

    func cast<A, B>(_ a: A, to _: B.Type) -> B { unsafeBitCast(a, to: B.self) }
    checkEqHash("Pair_IS",
        cast(M_Pair_IS(first: 7, second: longStr("p1")), to: Pair_IS.self),
        cast(M_Pair_IS(first: 7, second: longStr("p1")), to: Pair_IS.self),
        cast(M_Pair_IS(first: 8, second: longStr("p2")), to: Pair_IS.self))
    checkEqHash("Pair_DB",
        cast(M_Pair_DB(first: 2.5, second: true), to: Pair_DB.self),
        cast(M_Pair_DB(first: 2.5, second: true), to: Pair_DB.self),
        cast(M_Pair_DB(first: 3.5, second: false), to: Pair_DB.self))
    checkEqHash("Pair_SS",
        cast(M_Pair_SS(first: longStr("a"), second: longStr("b")), to: Pair_SS.self),
        cast(M_Pair_SS(first: longStr("a"), second: longStr("b")), to: Pair_SS.self),
        cast(M_Pair_SS(first: longStr("c"), second: longStr("b")), to: Pair_SS.self))
    checkEqHash("Either_IS",
        cast(M_Either_IS.right(longStr("er")), to: Either_IS.self),
        cast(M_Either_IS.right(longStr("er")), to: Either_IS.self),
        cast(M_Either_IS.left(99), to: Either_IS.self))
    checkEqHash("Either_ID",
        cast(M_Either_ID.left(12), to: Either_ID.self),
        cast(M_Either_ID.left(12), to: Either_ID.self),
        cast(M_Either_ID.right(4.5), to: Either_ID.self))
    checkEqHash("Either_BI",
        cast(M_Either_BI.left(true), to: Either_BI.self),
        cast(M_Either_BI.left(true), to: Either_BI.self),
        cast(M_Either_BI.right(123), to: Either_BI.self))

    // transform<A, B>
    var a1: Int = 42
    var mul: Int = 3
    let outStrPtr = UnsafeMutableRawPointer.allocate(byteCount: 16, alignment: 8)
    tr_is(&a1, { out, inp, ctx in
        let n = inp.assumingMemoryBound(to: Int.self).pointee
        let m = ctx!.assumingMemoryBound(to: Int.self).pointee
        out.assumingMemoryBound(to: String.self).initialize(to: "val=\(n * m)_long_result_str")
    }, &mul, outStrPtr)
    let ts = outStrPtr.assumingMemoryBound(to: String.self).move()
    outStrPtr.deallocate()

    var a2 = longStr("tr")
    var outI: Int = 0
    tr_si(&a2, { out, inp, _ in
        out.assumingMemoryBound(to: Int.self).initialize(to: inp.assumingMemoryBound(to: String.self).pointee.count)
    }, nil, &outI)

    var a3: Double = 3.5
    var outB: Bool = false
    tr_db(&a3, { out, inp, _ in
        out.assumingMemoryBound(to: Bool.self).initialize(to: inp.assumingMemoryBound(to: Double.self).pointee > 3.0)
    }, nil, &outB)
    print("transform: is=\(ts) si=\(outI) db=\(outB)")

    // maxOf<T: Comparable> (including IEEE NaN!)
    var i1 = 10, i2 = 25, iOut = 0
    max_i(&i1, &i2, &iOut)
    var d1 = 1.5, d2 = 2.5, dOut = 0.0
    max_d(&d1, &d2, &dOut)
    var dNan = Double.nan, dNanOut = 0.0
    max_d(&dNan, &d1, &dNanOut)
    var s1 = "apple_long_string_aaa", s2 = "zebra_long_string_zzz"
    var sOutPtr = UnsafeMutableRawPointer.allocate(byteCount: 16, alignment: 8)
    max_s(&s1, &s2, sOutPtr)
    let sMax = sOutPtr.assumingMemoryBound(to: String.self).move()
    sOutPtr.deallocate()
    print("maxOf: i=\(iOut) d=\(dOut) nan=\(dNanOut.isNaN) s=\(sMax)")

    // isEqual<T: Equatable> (including IEEE NaN!)
    var bT = true, bF = false
    var s1Copy = "apple_long_string_aaa"
    print("isEqual: i=\(eq_i(&i1,&i1)),\(eq_i(&i1,&i2)) d=\(eq_d(&d1,&d1)),\(eq_d(&dNan,&dNan)) b=\(eq_b(&bT,&bT)),\(eq_b(&bT,&bF)) s=\(eq_s(&s1,&s1Copy)),\(eq_s(&s1,&s2))")

    // 500-iter ARC stress on Pair_IS, Either_IS, max_s
    for i in 0..<500 {
        let p = cast(M_Pair_IS(first: i, second: longStr("pi", i)), to: Pair_IS.self)
        let e = cast(i % 2 == 0 ? M_Either_IS.right(longStr("ei", i)) : M_Either_IS.left(i), to: Either_IS.self)
        let _ = (p == p) && (e == e)
        var x = longStr("mx", i), y = longStr("my", i)
        let mp = UnsafeMutableRawPointer.allocate(byteCount: 16, alignment: 8)
        max_s(&x, &y, mp)
        _ = mp.assumingMemoryBound(to: String.self).move()
        mp.deallocate()
    }
    print("generic stress: done")
}
'''


def run(cmd, **kw):
    p = subprocess.run(cmd, text=True, capture_output=True, **kw)
    if p.returncode != 0:
        print("CMD FAILED:", " ".join(cmd))
        print("STDOUT:", p.stdout)
        print("STDERR:", p.stderr)
        sys.exit(1)
    return p


def main():
    sdk_mac = run(["xcrun", "--show-sdk-path", "--sdk", "macosx"]).stdout.strip()
    sdk_ios = run(["xcrun", "--show-sdk-path", "--sdk", "iphonesimulator"]).stdout.strip()

    # 1. Compile test_wave12a C binary strictly (-std=c11 -O2 -Wall -Wextra -Werror)
    print("[1/6] Compiling test_wave12a with -std=c11 -O2 -Wall -Wextra -Werror ...")
    bin_path = os.path.join(OUT, "test_wave12a")
    cc = subprocess.run([
        "clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-o", bin_path,
        os.path.join(SRC, "codegen_abi.c"),
        os.path.join(SRC, "codegen_enum.c"),
        os.path.join(SRC, "codegen_generics.c"),
        os.path.join(TESTS, "test_wave12a.c"),
    ], text=True, capture_output=True)
    if cc.returncode != 0:
        print("C compile failed:\n" + cc.stderr)
        sys.exit(1)
    print("  OK: 0 warnings, 0 errors")

    # 2. Emit stock Wave12AMod .o + rapidc Wave12AMod .o and time both
    print("[2/6] Building stock Wave12AMod (swift-frontend) vs rapidc Wave12AMod .o ...")
    mod_swift = os.path.join(OUT, "Wave12AMod.swift")
    with open(mod_swift, "w") as f:
        f.write(MOD_SWIFT)
    stock_o = os.path.join(OUT, "wave12a_stock.o")
    swiftmod = os.path.join(OUT, "Wave12AMod.swiftmodule")

    t0 = time.perf_counter()
    run([
        "xcrun", "swift-frontend", "-c", "-enable-testing", "-Onone",
        "-parse-as-library", "-sdk", sdk_mac, "-module-name", "Wave12AMod",
        "-emit-module-path", swiftmod, "-o", stock_o, mod_swift,
    ])
    t_swift = (time.perf_counter() - t0) * 1000.0

    rapid_o = os.path.join(OUT, "wave12a_rapid.o")
    t1 = time.perf_counter()
    p = run([bin_path, "--platform", "macos", "--out", rapid_o])
    t_rapid = (time.perf_counter() - t1) * 1000.0
    print(f"  {p.stdout.strip()}")
    print(f"  TIMING: swift-frontend={t_swift:.1f}ms vs rapidc={t_rapid:.1f}ms ({t_swift / max(t_rapid, 0.01):.1f}x faster)")

    # 3. Compile Driver.swift once and link against BOTH stock and rapidc .o
    print("[3/6] Compiling Driver.swift & running differential execution (5s timeout) ...")
    drv_swift = os.path.join(OUT, "Driver.swift")
    with open(drv_swift, "w") as f:
        f.write(DRIVER_SWIFT)
    drv_o = os.path.join(OUT, "Driver.o")
    run([
        "xcrun", "swift-frontend", "-c", "-Onone",
        "-sdk", sdk_mac, "-I", OUT, "-module-name", "Driver",
        "-o", drv_o, drv_swift,
    ])
    tc_lib = "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/macosx"
    swift_lib = os.path.join(sdk_mac, "usr/lib/swift")

    def link_and_run(obj_path, exe_name):
        exe = os.path.join(OUT, exe_name)
        link = subprocess.run([
            "clang", "-arch", "arm64", "-isysroot", sdk_mac,
            "-L", tc_lib, "-L", swift_lib,
            "-Wl,-rpath,/usr/lib/swift",
            drv_o, obj_path,
            "-lswiftCore", "-lswiftSwiftOnoneSupport", "-lswift_Concurrency",
            "-o", exe,
        ], text=True, capture_output=True)
        if link.returncode != 0:
            print(f"  LINK FAILED ({exe_name}):\n{link.stderr}")
            sys.exit(1)
        res = subprocess.run([exe], text=True, capture_output=True, timeout=5)
        if res.returncode != 0:
            print(f"  EXEC FAILED ({exe_name}, rc={res.returncode}):\n{res.stdout}\n{res.stderr}")
            sys.exit(1)
        return exe, res.stdout

    exe_stock, out_stock = link_and_run(stock_o, "driver_stock")
    exe_rapid, out_rapid = link_and_run(rapid_o, "driver_rapid")

    if out_stock != out_rapid:
        print("  OUTPUT MISMATCH!")
        sl = out_stock.splitlines()
        rl = out_rapid.splitlines()
        for idx in range(max(len(sl), len(rl))):
            a = sl[idx] if idx < len(sl) else "<EOF>"
            b = rl[idx] if idx < len(rl) else "<EOF>"
            if a != b:
                print(f"  line {idx+1}:")
                print(f"    STOCK: {a}")
                print(f"    RAPID: {b}")
        sys.exit(1)
    print(f"  OK: 100% IDENTICAL runtime stdout ({len(out_rapid.splitlines())} lines)!")
    for line in out_rapid.strip().splitlines():
        print("    | " + line)

    # 4. leaks -atExit check on rapidc binary
    print("[4/6] Running leaks -atExit on driver_rapid ...")
    lk = subprocess.run(["leaks", "-atExit", "--", exe_rapid], text=True, capture_output=True, timeout=15)
    m = re.search(r"(\d+) leaks? for (\d+) total leaked bytes", lk.stdout + lk.stderr)
    if not m or int(m.group(1)) != 0 or int(m.group(2)) != 0:
        print("  LEAKS DETECTED or unexpected output:")
        print(lk.stdout)
        print(lk.stderr)
        sys.exit(1)
    print(f"  OK: {m.group(0)}")

    # 5. dyld_info -validate_only on macOS binary + rapid-ld on ios-simulator
    print("[5/6] Validating macOS binary & iOS Simulator .o via rapid-ld + dyld_info -validate_only ...")
    run(["xcrun", "dyld_info", "-validate_only", exe_rapid])
    rapid_ios_o = os.path.join(OUT, "wave12a_rapid_iossim.o")
    run([bin_path, "--platform", "ios-simulator", "--out", rapid_ios_o])

    ios_main_swift = os.path.join(OUT, "IosMain.swift")
    with open(ios_main_swift, "w") as f:
        f.write(
            '@_silgen_name("w12a_dsi_meta") func dsi_meta() -> UnsafeRawPointer\n'
            '@_silgen_name("w12a_si_meta") func si_meta() -> UnsafeRawPointer\n'
            '@_silgen_name("w12a_res_i_meta") func ri_meta() -> UnsafeRawPointer\n'
            '@main struct App { static func main() {\n'
            '    print(dsi_meta(), si_meta(), ri_meta())\n'
            '} }\n'
        )
    ios_main_o = os.path.join(OUT, "IosMain.o")
    run([
        "xcrun", "swift-frontend", "-c", "-target", "arm64-apple-ios17.0-simulator",
        "-sdk", sdk_ios, "-parse-as-library", "-module-name", "IosMain",
        "-o", ios_main_o, ios_main_swift,
    ])
    ios_exe = os.path.join(OUT, "ios_sim_exe")
    rapid_ld = os.environ.get("RAPID_LD", os.path.expanduser("~/.cache/rapid/rapid-ld/rapid-ld"))
    symmap = os.environ.get("RAPID_IOS_SYMMAP", os.path.expanduser("~/.cache/rapid/ios_sim_symmap.bin"))
    rld = subprocess.run([
        rapid_ld, "--platform", "ios-simulator", "--symmap", symmap,
        "-o", ios_exe, ios_main_o, rapid_ios_o,
    ], text=True, capture_output=True)
    if rld.returncode != 0:
        print(f"  rapid-ld FAILED (rc={rld.returncode}):\n{rld.stderr}")
        sys.exit(1)
    run(["xcrun", "dyld_info", "-validate_only", ios_exe])
    print("  OK: rapid-ld + dyld_info -validate_only passed (0 errors)!")

    # 6. Done
    print("[6/6] ALL WAVE-12A CHECKS PASSED!")
    print(f"  macOS exes: {exe_stock}, {exe_rapid}")
    print(f"  iOS Sim exe: {ios_exe}")


if __name__ == "__main__":
    main()

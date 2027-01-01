// Every function of the Builtin module that lowering replaces by other instructions, once per kind of value.
//     swift-frontend -emit-silgen -parse-stdlib -module-name P builtins.swift
import Swift

public final class C { var n = 0 }
public class Tail {}
public struct Two { var a: C; var b: Int }

func takeInt(_ p: Builtin.RawPointer) -> Int { return Builtin.take(p) }
func takeTwo(_ p: Builtin.RawPointer) -> Two { return Builtin.take(p) }
func takeAny<T>(_ p: Builtin.RawPointer) -> T { return Builtin.take(p) }
func loadInt(_ p: Builtin.RawPointer) -> Int { return Builtin.loadRaw(p) }
func loadTwo(_ p: Builtin.RawPointer) -> Two { return Builtin.loadRaw(p) }
func loadAny<T>(_ p: Builtin.RawPointer) -> T { return Builtin.loadRaw(p) }
func storeInt(_ v: Int, _ p: Builtin.RawPointer) { Builtin.storeRaw(v, p) }
func storeTwo(_ v: Two, _ p: Builtin.RawPointer) { Builtin.storeRaw(v, p) }
func storeAny<T>(_ v: T, _ p: Builtin.RawPointer) { Builtin.storeRaw(v, p) }
func initInt(_ v: Int, _ p: Builtin.RawPointer) { Builtin.initialize(v, p) }
func initTwo(_ v: __owned Two, _ p: Builtin.RawPointer) { Builtin.initialize(v, p) }
func initAny<T>(_ v: __owned T, _ p: Builtin.RawPointer) { Builtin.initialize(v, p) }
func bind<T>(_ p: Builtin.RawPointer, _ n: Builtin.Word, _ t: T.Type) { Builtin.bindMemory(p, n, t) }
func rebind<T>(_ p: Builtin.RawPointer, _ n: Builtin.Word, _ t: T.Type) {
  let old = Builtin.bindMemory(p, n, t)
  Builtin.rebindMemory(p, old)
}
func gepInt(_ p: Builtin.RawPointer, _ n: Builtin.Word) -> Builtin.RawPointer { return Builtin.gep_Word(p, n, Int.self) }
func gepAny<T>(_ p: Builtin.RawPointer, _ n: Builtin.Word, _ t: T.Type) -> Builtin.RawPointer {
  return Builtin.gep_Word(p, n, T.self)
}
func gepRaw(_ p: Builtin.RawPointer, _ n: Builtin.Word) -> Builtin.RawPointer { return Builtin.gepRaw_Word(p, n) }
func alloc<T>(_ n: Builtin.Word, _ t: T.Type) -> Tail { return Builtin.allocWithTailElems_1(Tail.self, n, T.self) }
func allocDynamic<T>(_ n: Builtin.Word, _ c: Tail.Type, _ t: T.Type) -> Tail {
  return Builtin.allocWithTailElems_1(c, n, T.self)
}
func tail<T>(_ c: Tail, _ t: T.Type) -> Builtin.RawPointer { return Builtin.projectTailElems(c, T.self) }
func address(_ v: inout Two) -> Builtin.RawPointer { return Builtin.addressof(&v) }
func addressU<T>(_ v: inout T) -> Builtin.RawPointer { return Builtin.unprotectedAddressOf(&v) }
func addressB<T>(_ v: T) -> Builtin.RawPointer { return Builtin.addressOfBorrow(v) }
func addressBTwo(_ v: Two) -> Builtin.RawPointer { return Builtin.addressOfBorrow(v) }
func addressUB<T>(_ v: T) -> Builtin.RawPointer { return Builtin.unprotectedAddressOfBorrow(v) }
func fail(_ b: Builtin.Int1, _ p: Builtin.RawPointer) { Builtin.condfail_message(b, p) }
func never() -> Never { Builtin.unreachable() }
func never2() -> Never { Builtin.conditionallyUnreachable() }
func report(_ b: Builtin.Int1, _ p: Builtin.RawPointer) { Builtin.staticReport(b, b, p) }
func unique(_ c: inout C) -> Builtin.Int1 { return Builtin.isUnique(&c) }
func uniqueOpt(_ c: inout C?) -> Builtin.Int1 { return Builtin.isUnique(&c) }
func uniqueN(_ c: inout Builtin.BridgeObject) -> Builtin.Int1 { return Builtin.isUnique_native(&c) }
func begin(_ c: inout C) -> Builtin.Int1 { return Builtin.beginCOWMutation(&c) }
func beginN(_ c: inout Builtin.BridgeObject) -> Builtin.Int1 { return Builtin.beginCOWMutation_native(&c) }
func end(_ c: inout C) { Builtin.endCOWMutation(&c) }
func fix(_ c: C) { Builtin.fixLifetime(c) }
func fixAny<T>(_ c: T) { Builtin.fixLifetime(c) }
func depend(_ p: Builtin.RawPointer, _ c: C) -> Builtin.RawPointer { return Builtin.markDependence(p, c) }
func dependAny<T, U>(_ p: T, _ c: U) -> T { return Builtin.markDependence(p, c) }
func retain(_ c: C) { Builtin.retain(c) }
func release(_ c: C) { Builtin.release(c) }
func autorelease(_ c: C) { Builtin.autorelease(c) }
func toNative(_ c: C) -> Builtin.NativeObject { return Builtin.castToNativeObject(c) }
func toNativeU(_ c: AnyObject) -> Builtin.NativeObject { return Builtin.unsafeCastToNativeObject(c) }
func fromNative(_ c: Builtin.NativeObject) -> C { return Builtin.castFromNativeObject(c) }
func castRef(_ c: C) -> Tail { return Builtin.castReference(c) }
func castRefOpt(_ c: C?) -> Tail? { return Builtin.castReference(c) }
func castRefAny<T, U>(_ c: T) -> U { return Builtin.castReference(c) }
func reinterpretTrivial(_ c: Int) -> UInt { return Builtin.reinterpretCast(c) }
func reinterpretToTrivial(_ c: C) -> UInt { return Builtin.reinterpretCast(c) }
func reinterpretToRef(_ c: UInt) -> C { return Builtin.reinterpretCast(c) }
func reinterpretRef(_ c: C) -> Tail { return Builtin.reinterpretCast(c) }
func reinterpretTwo(_ c: Two) -> (C, Int) { return Builtin.reinterpretCast(c) }
func reinterpretAny<T, U>(_ c: T) -> U { return Builtin.reinterpretCast(c) }
func reinterpretAnyInt<T>(_ c: T) -> Int { return Builtin.reinterpretCast(c) }
func reinterpretIntAny<T>(_ c: Int) -> T { return Builtin.reinterpretCast(c) }
func toRaw(_ c: C) -> Builtin.RawPointer { return Builtin.bridgeToRawPointer(c) }
func toRawAny(_ c: AnyObject) -> Builtin.RawPointer { return Builtin.bridgeToRawPointer(c) }
func toRawNative(_ c: Builtin.NativeObject) -> Builtin.RawPointer { return Builtin.bridgeToRawPointer(c) }
func fromRaw(_ c: Builtin.RawPointer) -> C { return Builtin.bridgeFromRawPointer(c) }
struct Held { unowned(unsafe) var c: C }
func guaranteed(_ base: C, _ h: Held) -> C {
  var h = h
  return Builtin.convertUnownedUnsafeToGuaranteed(base, &h.c)
}
func toBridge(_ c: C, _ w: Builtin.Word) -> Builtin.BridgeObject { return Builtin.castToBridgeObject(c, w) }
func fromBridge(_ c: Builtin.BridgeObject) -> C { return Builtin.castReferenceFromBridgeObject(c) }
func bits(_ c: Builtin.BridgeObject) -> Builtin.Word { return Builtin.castBitPatternFromBridgeObject(c) }
func classify(_ c: Builtin.BridgeObject) -> (Builtin.Int1, Builtin.Int1) { return Builtin.classifyBridgeObject(c) }
func value(_ v: Builtin.Int64) -> Builtin.BridgeObject { return Builtin.valueToBridgeObject(v) }

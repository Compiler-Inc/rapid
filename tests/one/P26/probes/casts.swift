// Casts and counts whose types decide how they are done: one word, two words, unknown, tagged. For tt/odd.tt.
//     swift-frontend -emit-silgen -parse-stdlib -module-name P casts.swift
import Swift

public final class C { var n = 0 }
public class Tail {}
public protocol P: AnyObject {}
struct Wrap { var c: C }
func makeC() -> C { return C() }
func side() -> Builtin.RawPointer { Builtin.unreachable() }

func toNativeP(_ c: any P) -> Builtin.NativeObject { return Builtin.unsafeCastToNativeObject(c) }
func castRefP(_ c: any P) -> C { return Builtin.castReference(c) }
func castRefToP(_ c: C) -> any P { return Builtin.castReference(c) }
func castRefObj<T: AnyObject>(_ c: T) -> C { return Builtin.castReference(c) }
func castRefFromObj<T: AnyObject>(_ c: C) -> T { return Builtin.castReference(c) }
func castRefAnyC<T>(_ c: T) -> C { return Builtin.castReference(c) }
func bridgeToC(_ c: Builtin.BridgeObject) -> C { return Builtin.castReference(c) }
func cToBridge(_ c: C) -> Builtin.BridgeObject { return Builtin.castReference(c) }
func bridgeOpt(_ c: Builtin.BridgeObject?) -> C? { return Builtin.castReference(c) }
func bridgeRaw(_ c: Builtin.BridgeObject) -> Builtin.RawPointer { return Builtin.bridgeToRawPointer(c) }
func rawBridge(_ p: Builtin.RawPointer) -> Builtin.BridgeObject { return Builtin.bridgeFromRawPointer(p) }
func toRawOpt(_ c: C?) -> Builtin.RawPointer { return Builtin.bridgeToRawPointer(c) }
func fromRawOpt(_ p: Builtin.RawPointer) -> C? { return Builtin.bridgeFromRawPointer(p) }
func uniqueT<T>(_ c: inout T) -> Builtin.Int1 { return Builtin.isUnique(&c) }
func beginOpt(_ c: inout C?) -> Builtin.Int1 { return Builtin.beginCOWMutation(&c) }
func reNative(_ c: Builtin.BridgeObject) -> C { return Builtin.reinterpretCast(c) }
func reP(_ c: any P) -> C { return Builtin.reinterpretCast(c) }
func retainWrap(_ c: Wrap) { Builtin.retain(c) }
func fixTemp() { Builtin.fixLifetime(makeC()) }
func storeOrder() { Builtin.storeRaw(makeC(), side()) }

// Each definition keeps its declared entry and return convention under optimization.
public final class Handle {}
public protocol Read { func read() -> Int }
public protocol Record: AnyObject { func update() }
public struct Unit {}
public struct Three { var x, y, z: UInt8 }
public struct Pair32 { var a, b: Int32 }
public struct OneLong { var a: Int64; var b: UInt8 }
public struct Mixed { var a: Int16; var b: Double; var c: Int8 }
public struct Nested { var a: Three; var b: Int16; var c: UInt8 }
public struct Alt { var a: UInt8; var b: Float; var c, d: UInt16 }
public struct Five { var a, b, c, d, e: UInt }
public struct Tiny { var a: UInt8; var b: Int16; var c: UInt8 }
public struct Packed { var a, b: Float16; var c: UInt8; var d: UInt16 }
public struct XY { var x, y: Float }
public struct Wide { var a, b, c, d: Double }
public struct Split { var a: Int; var b: Double; var c: UInt8; var d: Float; var e: UInt8 }
public enum Two { case a, b }
public enum Color { case red, green, blue }
public enum Single { case item(Double) }
public enum Choice { case a(Int), b(Double) }
public enum Weight { case a(Double), b(Double) }
public enum WideChoice { case a(String), b(Int, UInt8), missing }
public indirect enum Link { case end, next(Link) }
public enum Payload { case one(Double), nothing }
public enum Short { case a(Int8), b(Int16), empty }

@_silgen_name("probe_Byte")
public func echoByte(_ v: UInt8) -> UInt8 { v }
@_silgen_name("probe_Bit")
public func echoBit(_ v: Bool) -> Bool { v }
@_silgen_name("probe_Half")
public func echoHalf(_ v: Float16) -> Float16 { v }
@_silgen_name("probe_Quad")
public func echoQuad(_ v: Int128) -> Int128 { v }
@_silgen_name("probe_Text")
public func echoText(_ v: String) -> String { v }
@_silgen_name("probe_Object")
public func echoObject(_ v: Handle) -> Handle { v }
@_silgen_name("probe_FRef")
public func echoFRef(_ v: @escaping (Int) -> Int) -> (Int) -> Int { v }
@_silgen_name("probe_Ints")
public func echoInts(_ v: [Int]) -> [Int] { v }
@_silgen_name("probe_Empty")
public func echoEmpty(_ v: Unit) -> Unit { v }
@_silgen_name("probe_Three")
public func echoThree(_ v: Three) -> Three { v }
@_silgen_name("probe_Pair32")
public func echoPair32(_ v: Pair32) -> Pair32 { v }
@_silgen_name("probe_OneLong")
public func echoOneLong(_ v: OneLong) -> OneLong { v }
@_silgen_name("probe_Mixed")
public func echoMixed(_ v: Mixed) -> Mixed { v }
@_silgen_name("probe_Nested")
public func echoNested(_ v: Nested) -> Nested { v }
@_silgen_name("probe_Alt")
public func echoAlt(_ v: Alt) -> Alt { v }
@_silgen_name("probe_Five")
public func echoFive(_ v: Five) -> Five { v }
@_silgen_name("probe_Tiny")
public func echoTiny(_ v: Tiny) -> Tiny { v }
@_silgen_name("probe_Packed")
public func echoPacked(_ v: Packed) -> Packed { v }
@_silgen_name("probe_XY")
public func echoXY(_ v: XY) -> XY { v }
@_silgen_name("probe_Wide")
public func echoWide(_ v: Wide) -> Wide { v }
@_silgen_name("probe_Split")
public func echoSplit(_ v: Split) -> Split { v }
@_silgen_name("probe_Vec")
public func echoVec(_ v: SIMD4<Float>) -> SIMD4<Float> { v }
@_silgen_name("probe_Vec3")
public func echoVec3(_ v: SIMD3<Float>) -> SIMD3<Float> { v }
@_silgen_name("probe_Vec8")
public func echoVec8(_ v: SIMD8<Float>) -> SIMD8<Float> { v }
@_silgen_name("probe_Vec16")
public func echoVec16(_ v: SIMD16<Float>) -> SIMD16<Float> { v }
@_silgen_name("probe_Vec32")
public func echoVec32(_ v: SIMD32<Float>) -> SIMD32<Float> { v }
@_silgen_name("probe_TinyFP")
public func echoTinyFP(_ v: SIMD2<Float16>) -> SIMD2<Float16> { v }
@_silgen_name("probe_TinyU8")
public func echoTinyU8(_ v: SIMD2<UInt8>) -> SIMD2<UInt8> { v }
@_silgen_name("probe_Tuple")
public func echoTuple(_ v: (UInt8, UInt8, UInt8)) -> (UInt8, UInt8, UInt8) { v }
@_silgen_name("probe_PairT")
public func echoPairT(_ v: (Int32, Int32)) -> (Int32, Int32) { v }
@_silgen_name("probe_FloatT")
public func echoFloatT(_ v: (Double, Float, Float)) -> (Double, Float, Float) { v }
@_silgen_name("probe_FiveT")
public func echoFiveT(_ v: (Int, Int, Int, Int, Int)) -> (Int, Int, Int, Int, Int) { v }
@_silgen_name("probe_Meta")
public func echoMeta(_ v: UInt8.Type) -> UInt8.Type { v }
@_silgen_name("probe_ClassMeta")
public func echoClassMeta(_ v: Handle.Type) -> Handle.Type { v }
@_silgen_name("probe_ProtoMeta")
public func echoProtoMeta(_ v: any Read.Type) -> any Read.Type { v }
@_silgen_name("probe_AnyMeta")
public func echoAnyMeta(_ v: Any.Type) -> Any.Type { v }
@_silgen_name("probe_SomeMeta")
public func echoSomeMeta(_ v: UInt8.Type?) -> UInt8.Type? { v }
@_silgen_name("probe_SomeClass")
public func echoSomeClass(_ v: Handle?) -> Handle? { v }
@_silgen_name("probe_SomeByte")
public func echoSomeByte(_ v: UInt8?) -> UInt8? { v }
@_silgen_name("probe_SomeHalf")
public func echoSomeHalf(_ v: Float16?) -> Float16? { v }
@_silgen_name("probe_SomeWord")
public func echoSomeWord(_ v: UInt32?) -> UInt32? { v }
@_silgen_name("probe_SomeReal")
public func echoSomeReal(_ v: Float?) -> Float? { v }
@_silgen_name("probe_SomeDouble")
public func echoSomeDouble(_ v: Double?) -> Double? { v }
@_silgen_name("probe_SomeQuad")
public func echoSomeQuad(_ v: Int128?) -> Int128? { v }
@_silgen_name("probe_SomeInt")
public func echoSomeInt(_ v: Int?) -> Int? { v }
@_silgen_name("probe_TwiceInt")
public func echoTwiceInt(_ v: Int??) -> Int?? { v }
@_silgen_name("probe_SomeBool")
public func echoSomeBool(_ v: Bool?) -> Bool? { v }
@_silgen_name("probe_TwiceBool")
public func echoTwiceBool(_ v: Bool??) -> Bool?? { v }
@_silgen_name("probe_SomeText")
public func echoSomeText(_ v: String?) -> String? { v }
@_silgen_name("probe_SomeThree")
public func echoSomeThree(_ v: Three?) -> Three? { v }
@_silgen_name("probe_SomePair")
public func echoSomePair(_ v: Pair32?) -> Pair32? { v }
@_silgen_name("probe_SomeVec")
public func echoSomeVec(_ v: SIMD4<Float>?) -> SIMD4<Float>? { v }
@_silgen_name("probe_SomeFloatT")
public func echoSomeFloatT(_ v: (Double, Float, Float)?) -> (Double, Float, Float)? { v }
@_silgen_name("probe_SomeDoubleT")
public func echoSomeDoubleT(_ v: (Double, Double)?) -> (Double, Double)? { v }
@_silgen_name("probe_SomeDouble4")
public func echoSomeDouble4(_ v: (Double, Double, Double, Double)?) -> (Double, Double, Double, Double)? { v }
@_silgen_name("probe_SomeXY")
public func echoSomeXY(_ v: XY?) -> XY? { v }
@_silgen_name("probe_SomeHandle")
public func echoSomeHandle(_ v: Handle?) -> Handle? { v }
@_silgen_name("probe_SomeArr")
public func echoSomeArr(_ v: [Int]?) -> [Int]? { v }
@_silgen_name("probe_SomeFunc")
public func echoSomeFunc(_ v: ((Int) -> Int)?) -> ((Int) -> Int)? { v }
@_silgen_name("probe_Two")
public func echoTwo(_ v: Two) -> Two { v }
@_silgen_name("probe_Color")
public func echoColor(_ v: Color) -> Color { v }
@_silgen_name("probe_Single")
public func echoSingle(_ v: Single) -> Single { v }
@_silgen_name("probe_Choice")
public func echoChoice(_ v: Choice) -> Choice { v }
@_silgen_name("probe_Weight")
public func echoWeight(_ v: Weight) -> Weight { v }
@_silgen_name("probe_WideChoice")
public func echoWideChoice(_ v: WideChoice) -> WideChoice { v }
@_silgen_name("probe_Link")
public func echoLink(_ v: Link) -> Link { v }
@_silgen_name("probe_Payload")
public func echoPayload(_ v: Payload) -> Payload { v }
@_silgen_name("probe_Short")
public func echoShort(_ v: Short) -> Short { v }
@_silgen_name("probe_Any")
public func echoAny(_ v: Any) -> Any { v }
@_silgen_name("probe_AnyObject")
public func echoAnyObject(_ v: AnyObject) -> AnyObject { v }
@_silgen_name("probe_Exist")
public func echoExist(_ v: any Read) -> any Read { v }
@_silgen_name("probe_ObjectExist")
public func echoObjectExist(_ v: any Record) -> any Record { v }
@_silgen_name("probe_SomeReader")
public func echoSomeReader(_ v: (any Read)?) -> (any Read)? { v }
@_silgen_name("probe_Failure")
public func echoFailure(_ v: any Error) -> any Error { v }
@_silgen_name("probe_EmptyTuple")
public func echoEmptyTuple(_ v: ()) -> () { v }

public struct RefWrap {
    public var instance: Handle
    @_silgen_name("entry_refSelf") public func read(_ tag: Int) -> Int { tag }
}
public struct Labelled<T> {
    public var item: T
    @_silgen_name("entry_genericSelf") public func read(_ tag: Int) -> Int { tag }
}
extension Five {
    @_silgen_name("entry_largeSelf") public func read(_ tag: Int) -> Int { tag }
    @_silgen_name("entry_largeMutate") public mutating func write(_ tag: Int) { a = UInt(tag) }
}
extension Handle {
    @_silgen_name("entry_classMethod") public class func test(_ tag: Int) -> Int { tag }
    @_silgen_name("entry_classSelf") public func read(_ tag: Int) -> Int { tag }
}
extension Unit {
    @_silgen_name("entry_valueStatic") public static func test(_ tag: Int) -> Int { tag }
    @_silgen_name("entry_valueEmpty") public func read(_ tag: Int) -> Int { tag }
}
@_silgen_name("entry_single") public func single<T>(_ x: T) -> T { x }
@_silgen_name("entry_multiple") public func multiple<T, U>(_ x: T, _ y: U) -> (T, U) { (x,y) }
@_silgen_name("entry_mix") public func mix<T>(_ x: T) -> (T, Int) { (x,1) }
@_silgen_name("entry_bytes") public func bytes<T>(_ x: T) -> (UInt8,T,UInt8) { (5,x,6) }
@_silgen_name("entry_many") public func many<T>(_ x: T) -> (T, Five) { (x,Five(a:1,b:2,c:3,d:4,e:5)) }
@_silgen_name("entry_indirectAsync") public func indirectAsync<T>(_ x: T) async -> T { x }
@_silgen_name("entry_asyncLarge") public func asyncLarge(_ x: Five) async -> Five { x }
@_silgen_name("entry_asyncSmall") public func asyncSmall(_ x: Int) async -> (Int,Int) { (x,x) }
@_silgen_name("entry_throwLarge") public func throwLarge(_ x: Five) throws -> Five { x }
@_silgen_name("entry_genera") public func genera<T: AnyObject>(_ x: T) -> (T, T.Type) { (x, T.self) }
@_silgen_name("entry_objmeta") public func objmeta(_ x: AnyObject.Type) -> AnyObject.Type { x }
@_silgen_name("entry_any") public func anyValue(_ x: Any) -> (Any,Int) { (x,0) }
@_silgen_name("entry_raw") public func raw(_ a: Int8?, _ b: Int16?, _ c: Int32?) -> (Int8, Int16, Int32) {
    (a ?? 0, b ?? 0, c ?? 0)
}
@_silgen_name("entry_pair") public func pair(_ a: UInt128, _ b: UInt128) -> (UInt128,UInt128) { (a,b) }
@_silgen_name("entry_triple") public func triple(_ a: UInt128, _ b: UInt128) -> (UInt128,UInt128,UInt32) { (a,b,0) }
@_silgen_name("entry_vector") public func vector(_ a: SIMD2<Int16>,_ b: SIMD4<Int16>,_ c: SIMD2<Int32>) {}
@_silgen_name("entry_holes") public func holes(_ a: UInt8, _ b: Double, _ c: UInt8) -> (UInt8,Double,UInt8) { (a,b,c) }

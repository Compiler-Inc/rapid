cc(_:_:_:)	@$s1M2ccyySo5OBaseC_So4OGenCySo8NSStringCGSo6OProto_ptF	@convention(thin) (@guaranteed OBase, @guaranteed OGen<NSString>, @guaranteed any OProto) -> ()
Int32.init(_builtinIntegerLiteral:)	@$ss5Int32V22_builtinIntegerLiteralABBI_tcfC	@convention(method) (Builtin.IntLiteral, @thin Int32.Type) -> Int32
Double.init(_builtinIntegerLiteral:)	@$sSd22_builtinIntegerLiteralSdBI_tcfC	@convention(method) (Builtin.IntLiteral, @thin Double.Type) -> Double
Bool.init(_builtinBooleanLiteral:)	@$sSb22_builtinBooleanLiteralSbBi1__tcfC	@convention(method) (Builtin.Int1, @thin Bool.Type) -> Bool
@objc c_int(_:_:_:)	@$sSo5c_intys5Int32VAC_SdSbtFTo	@convention(c) (Int32, Double, Bool) -> Int32
@objc c_void()	@$sSo6c_voidyyFTo	@convention(c) () -> ()
CPlain.init(a:b:)	@$sSo6CPlaina1a1bABs5Int32V_SdtcfC	@convention(method) (Int32, Double, @thin CPlain.Type) -> CPlain
CPlain.init()	@$sSo6CPlainaABycfC	@convention(method) (@thin CPlain.Type) -> CPlain
_convertInOutToPointerArgument<A>(_:)	@$ss30_convertInOutToPointerArgumentyxBps01_E0RzlF	@convention(thin) <τ_0_0 where τ_0_0 : _Pointer> (Builtin.RawPointer) -> @out τ_0_0
@objc c_plain(_:_:_:)	@$sSo7c_plainySo6CPlainaAC_SPyACGSpyACGtFTo	@convention(c) (CPlain, UnsafePointer<CPlain>, UnsafeMutablePointer<CPlain>) -> CPlain
static KOpts.A.getter	@$sSo5KOptsV1AABvgZ	@convention(method) (@thin KOpts.Type) -> KOpts
@objc c_enum(_:_:)	@$sSo6c_enumySo5KEnumVAC_So5KOptsVtFTo	@convention(c) (KEnum, KOpts) -> KEnum
String.init(_builtinStringLiteral:utf8CodeUnitCount:isASCII:)	@$sSS21_builtinStringLiteral17utf8CodeUnitCount7isASCIISSBp_BwBi1_tcfC	@convention(method) (Builtin.RawPointer, Builtin.Word, Builtin.Int1, @thin String.Type) -> @owned String
_convertConstStringToUTF8PointerArgument<A>(_:)	@$ss40_convertConstStringToUTF8PointerArgumentyyXlSg_xtSSs01_F0RzlF	@convention(thin) <τ_0_0 where τ_0_0 : _Pointer> (@guaranteed String) -> (@owned Optional<AnyObject>, @out τ_0_0)
@objc c_str(_:_:)	@$sSo5c_strySPys4Int8VGAD_SpyACGSgtFTo	@convention(c) (UnsafePointer<Int8>, Optional<UnsafeMutablePointer<Int8>>) -> UnsafePointer<Int8>
closure #1 in cc(_:_:_:)	@$s1M2ccyySo5OBaseC_So4OGenCySo8NSStringCGSo6OProto_ptFys5Int32VcfU_	@convention(thin) (Int32) -> ()
@objc closure #1 in cc(_:_:_:)	@$s1M2ccyySo5OBaseC_So4OGenCySo8NSStringCGSo6OProto_ptFys5Int32VcfU_To	@convention(c) (Int32) -> ()
@objc c_fn(_:_:)	@$sSo4c_fnyyys5Int32VXC_SvSgtFTo	@convention(c) (@convention(c) (Int32) -> (), Optional<UnsafeMutableRawPointer>) -> ()
closure #2 in cc(_:_:_:)	@$s1M2ccyySo5OBaseC_So4OGenCySo8NSStringCGSo6OProto_ptFys5Int32VcfU0_	@convention(thin) (Int32) -> ()
thunk for @escaping @callee_guaranteed (@unowned Int32) -> ()	@$ss5Int32VIegy_ABIeyBy_TR	@convention(c) (@inout_aliasable @block_storage @callee_guaranteed (Int32) -> (), Int32) -> ()
@objc c_blk(_:_:)	@$sSo5c_blkyyys5Int32Vc_ySS_yptcSgtFTo	@convention(c) (@convention(block) (Int32) -> (), Optional<@convention(block) (NSString, AnyObject) -> ()>) -> ()
closure #3 in cc(_:_:_:)	@$s1M2ccyySo5OBaseC_So4OGenCySo8NSStringCGSo6OProto_ptFySSXEfU1_	@convention(thin) (@guaranteed String) -> ()
thunk for @callee_guaranteed (@guaranteed String) -> ()	@$sSSIgg_SSIegg_TR	@convention(thin) (@guaranteed String, @guaranteed @noescape @callee_guaranteed (@guaranteed String) -> ()) -> ()
thunk for @escaping @callee_guaranteed (@guaranteed String) -> ()	@$sSSIegg_So8NSStringCIyBy_TR	@convention(c) (@inout_aliasable @block_storage @callee_guaranteed (@guaranteed String) -> (), NSString) -> ()
static String._unconditionallyBridgeFromObjectiveC(_:)	@$sSS10FoundationE36_unconditionallyBridgeFromObjectiveCySSSo8NSStringCSgFZ	@convention(method) (@guaranteed Optional<NSString>, @thin String.Type) -> @owned String
@objc c_blk_ne(_:)	@$sSo8c_blk_neyyySSXEFTo	@convention(c) (@convention(block) @noescape (NSString) -> ()) -> ()
String._bridgeToObjectiveC()	@$sSS10FoundationE19_bridgeToObjectiveCSo8NSStringCyF	@convention(method) (@guaranteed String) -> @owned NSString
_allocateUninitializedArray<A>(_:)	@$ss27_allocateUninitializedArrayySayxG_BptBwlF	@convention(thin) <τ_0_0> (Builtin.Word) -> (@owned Array<τ_0_0>, Builtin.RawPointer)
_finalizeUninitializedArray<A>(_:)	@$ss27_finalizeUninitializedArrayySayxGABnlF	@convention(thin) <τ_0_0> (@owned Array<τ_0_0>) -> @owned Array<τ_0_0>
Array._bridgeToObjectiveC()	@$sSa10FoundationE19_bridgeToObjectiveCSo7NSArrayCyF	@convention(method) <τ_0_0> (@guaranteed Array<τ_0_0>) -> @owned NSArray
Int.init(_builtinIntegerLiteral:)	@$sSi22_builtinIntegerLiteralSiBI_tcfC	@convention(method) (Builtin.IntLiteral, @thin Int.Type) -> Int
Int._bridgeToObjectiveC()	@$sSi10FoundationE19_bridgeToObjectiveCSo8NSNumberCyF	@convention(method) (Int) -> @owned NSNumber
_bridgeAnythingToObjectiveC<A>(_:)	@$ss27_bridgeAnythingToObjectiveCyyXlxlF	@convention(thin) <τ_0_0> (@in_guaranteed τ_0_0) -> @owned AnyObject
@objc c_obj(_:_:_:_:)	@$sSo5c_objyS2S_SaySSGypypSgtFTo	@convention(c) (NSString, NSArray, AnyObject, Optional<AnyObject>) -> @autoreleased Optional<NSString>
@objc c_cf_get(_:)	@$sSo8c_cf_getys9UnmanagedVySo11CFStringRefaGAEFTo	@convention(c) (CFString) -> Unmanaged<CFString>
@objc c_cf_ret(_:_:)	@$sSo8c_cf_retySo11CFStringRefaAC_yXltFTo	@convention(c) (CFString, AnyObject) -> @owned CFString
@objc CMyCreateThing(_:)	@$sSo14CMyCreateThingys9UnmanagedVySo11CFStringRefaGAEnFTo	@convention(c) (@owned CFString) -> Unmanaged<CFString>
@objc CMyCopyThing(_:)	@$sSo12CMyCopyThingySo11CFStringRefaACFTo	@convention(c) (CFString) -> @owned CFString
@objc CMyGetThing(_:)	@$sSo11CMyGetThingySo11CFStringRefaACFTo	@convention(c) (CFString) -> @autoreleased CFString
static CGRect.zero.getter	@$sSo6CGRectV12CoreGraphicsE4zeroABvgZ	@convention(method) (@thin CGRect.Type) -> CGRect
CGFloat.init(integerLiteral:)	@$s12CoreGraphics7CGFloatV14integerLiteralACSi_tcfC	@convention(method) (Int, @thin CGFloat.Type) -> CGFloat
@objc c_rect(_:_:)	@$sSo6c_rectySo6CGRectVAC_12CoreGraphics7CGFloatVtFTo	@convention(c) (CGRect, CGFloat) -> CGRect
@objc c_cls(_:)	@$sSo5c_clsyyXlXpyXlXpFTo	@convention(c) (@objc_metatype any AnyObject.Type) -> @objc_metatype any AnyObject.Type
@objc c_sel(_:)	@$sSo5c_sely10ObjectiveC8SelectorVADFTo	@convention(c) (Selector) -> Selector
KName.init(rawValue:)	@$sSo5KNamea8rawValueABSS_tcfC	@convention(method) (@owned String, @thin KName.Type) -> @owned KName
@objc c_name(_:)	@$sSo6c_nameySo5KNameaACFTo	@convention(c) (KName) -> @autoreleased KName
@objc c_ret(_:)	@$sSo5c_retyypypnFTo	@convention(c) (@owned AnyObject) -> @owned AnyObject
_bridgeAnyObjectToAny(_:)	@$ss018_bridgeAnyObjectToB0yypyXlSgF	@convention(thin) (@guaranteed Optional<AnyObject>) -> @out Any
mm(_:_:_:)	@$s1M2mmyySo5OBaseC_So4OGenCySo8NSStringCGSo6OProto_ptYaKF	@convention(thin) @async (@guaranteed OBase, @guaranteed OGen<NSString>, @guaranteed any OProto) -> @error any Error
OBase.__allocating_init()	@$sSo5OBaseCABycfC	@convention(method) (@thick OBase.Type) -> @owned OBase
OBase.__allocating_init(name:count:)	@$sSo5OBaseC4name5countABSS_SitcfC	@convention(method) (@owned String, Int, @thick OBase.Type) -> @owned OBase
OBase.__allocating_init(path:)	@$sSo5OBaseC4pathABSS_tKcfC	@convention(method) (@owned String, @thick OBase.Type) -> (@owned OBase, @error any Error)
@nonobjc OBase.__allocating_init(number:)	@$sSo5OBaseC6numberABSi_tcfCTO	@convention(method) (Int, @thick OBase.Type) -> @owned OBase
Dictionary.init(dictionaryLiteral:)	@$sSD17dictionaryLiteralSDyxq_Gx_q_td_tcfC	@convention(method) <τ_0_0, τ_0_1 where τ_0_0 : Hashable> (@owned Array<(τ_0_0, τ_0_1)>, @thin Dictionary<τ_0_0, τ_0_1>.Type) -> @owned Dictionary<τ_0_0, τ_0_1>
Dictionary._bridgeToObjectiveC()	@$sSD10FoundationE19_bridgeToObjectiveCSo12NSDictionaryCyF	@convention(method) <τ_0_0, τ_0_1 where τ_0_0 : Hashable> (@guaranteed Dictionary<τ_0_0, τ_0_1>) -> @owned NSDictionary
static Array._unconditionallyBridgeFromObjectiveC(_:)	@$sSa10FoundationE36_unconditionallyBridgeFromObjectiveCySayxGSo7NSArrayCSgFZ	@convention(method) <τ_0_0> (@guaranteed Optional<NSArray>, @thin Array<τ_0_0>.Type) -> @owned Array<τ_0_0>
_convertNSErrorToError(_:)	@$s10Foundation22_convertNSErrorToErrorys0E0_pSo0C0CSgF	@convention(thin) (@guaranteed Optional<NSError>) -> @owned any Error
closure #1 in mm(_:_:_:)	@$s1M2mmyySo5OBaseC_So4OGenCySo8NSStringCGSo6OProto_ptYaKFySS_s5Error_pSgtcfU_	@convention(thin) (@guaranteed String, @guaranteed Optional<any Error>) -> ()
thunk for @escaping @callee_guaranteed (@guaranteed String, @guaranteed Error?) -> ()	@$sSSs5Error_pSgIeggg_So8NSStringCSo7NSErrorCSgIeyByy_TR	@convention(c) (@inout_aliasable @block_storage @callee_guaranteed (@guaranteed String, @guaranteed Optional<any Error>) -> (), NSString, Optional<NSError>) -> ()
closure #2 in mm(_:_:_:)	@$s1M2mmyySo5OBaseC_So4OGenCySo8NSStringCGSo6OProto_ptYaKFyypXEfU0_	@convention(thin) (@in_guaranteed Any) -> ()
thunk for @callee_guaranteed (@in_guaranteed Any) -> ()	@$sypIgn_ypIegn_TR	@convention(thin) (@in_guaranteed Any, @guaranteed @noescape @callee_guaranteed (@in_guaranteed Any) -> ()) -> ()
thunk for @escaping @callee_guaranteed (@in_guaranteed Any) -> ()	@$sypIegn_yXlIyBy_TR	@convention(c) (@inout_aliasable @block_storage @callee_guaranteed (@in_guaranteed Any) -> (), AnyObject) -> ()
@objc completion handler block implementation for @escaping @callee_unowned @convention(block) @Sendable (@unowned NSString?, @unowned NSError?) -> () with result type String	@$sSo8NSStringCSgSo7NSErrorCSgIeyBhyy_SSTz_	@convention(c) @Sendable (@inout_aliasable @block_storage Any, Optional<NSString>, Optional<NSError>) -> ()
_resumeUnsafeThrowingContinuationWithError<A>(_:_:)	@$ss42_resumeUnsafeThrowingContinuationWithErroryySccyxs0F0_pG_sAB_pntlF	@convention(thin) <τ_0_0> (UnsafeContinuation<τ_0_0, any Error>, @owned any Error) -> ()
_resumeUnsafeThrowingContinuation<A>(_:_:)	@$ss33_resumeUnsafeThrowingContinuationyySccyxs5Error_pG_xntlF	@convention(thin) <τ_0_0> (UnsafeContinuation<τ_0_0, any Error>, @sil_sending @in τ_0_0) -> ()
@objc completion handler block implementation for @escaping @callee_unowned @convention(block) @Sendable () -> () with result type ()	@$sIeyBh_ytTz_	@convention(c) @Sendable (@inout_aliasable @block_storage Any) -> ()
_resumeUnsafeContinuation<A>(_:_:)	@$ss25_resumeUnsafeContinuationyySccyxs5NeverOG_xntlF	@convention(thin) <τ_0_0> (UnsafeContinuation<τ_0_0, Never>, @sil_sending @in τ_0_0) -> ()
thunk for @escaping @callee_unowned @convention(block) (@unowned Int32) -> ()	@$ss5Int32VIeyBy_ABIegy_TR	@convention(thin) (Int32, @guaranteed @convention(block) (Int32) -> ()) -> ()
thunk for @escaping @callee_unowned @convention(block) (@unowned Int) -> ()	@$sSiIeyBy_SiIegy_TR	@convention(thin) (Int, @guaranteed @convention(block) (Int) -> ()) -> ()
UInt.init(_builtinIntegerLiteral:)	@$sSu22_builtinIntegerLiteralSuBI_tcfC	@convention(method) (Builtin.IntLiteral, @thin UInt.Type) -> UInt
StaticString.init(_builtinStringLiteral:utf8CodeUnitCount:isASCII:)	@$ss12StaticStringV08_builtinB7Literal17utf8CodeUnitCount7isASCIIABBp_BwBi1_tcfC	@convention(method) (Builtin.RawPointer, Builtin.Word, Builtin.Int1, @thin StaticString.Type) -> StaticString
NSString.init(stringLiteral:)	@$sSo8NSStringC10FoundationE13stringLiteralABs12StaticStringV_tcfC	@convention(method) (StaticString, @thick NSString.Type) -> @owned NSString
thunk for @escaping @callee_guaranteed (@unowned Swift.AnyObject) -> (@unowned Int)	@$syXlSiIegyd_ypSiIegnd_TR	@convention(thin) (@in_guaranteed Any, @guaranteed @callee_guaranteed (AnyObject) -> Int) -> Int
thunk for @escaping @callee_guaranteed () -> (@owned NSString?)	@$sSo8NSStringCSgIego_SSIego_TR	@convention(thin) (@guaranteed @callee_guaranteed () -> @owned Optional<NSString>) -> @owned String
variable initialization expression of Sub.plainSwift	@$s1M3SubC10plainSwiftSivpfi	@convention(thin) () -> Int
Sub.plainSwift.getter	@$s1M3SubC10plainSwiftSivg	@convention(method) (@guaranteed Sub) -> Int
Sub.plainSwift.setter	@$s1M3SubC10plainSwiftSivs	@convention(method) (Int, @guaranteed Sub) -> ()
Sub.plainSwift.modify	@$s1M3SubC10plainSwiftSivM	@yield_once @convention(method) (@guaranteed Sub) -> @yields @inout Int
variable initialization expression of Sub.os	@$s1M3SubC2osSSvpfi	@convention(thin) () -> @owned String
@objc Sub.os.getter	@$s1M3SubC2osSSvgTo	@convention(objc_method) (Sub) -> @autoreleased NSString
Sub.os.getter	@$s1M3SubC2osSSvg	@convention(method) (@guaranteed Sub) -> @owned String
@objc Sub.os.setter	@$s1M3SubC2osSSvsTo	@convention(objc_method) (NSString, Sub) -> ()
Sub.os.setter	@$s1M3SubC2osSSvs	@convention(method) (@owned String, @guaranteed Sub) -> ()
Sub.os.modify	@$s1M3SubC2osSSvM	@yield_once @convention(method) (@guaranteed Sub) -> @yields @inout String
variable initialization expression of Sub.oi	@$s1M3SubC2oiSivpfi	@convention(thin) () -> Int
@objc Sub.oi.getter	@$s1M3SubC2oiSivgTo	@convention(objc_method) (Sub) -> Int
Sub.oi.getter	@$s1M3SubC2oiSivg	@convention(method) (@guaranteed Sub) -> Int
@objc Sub.oi.setter	@$s1M3SubC2oiSivsTo	@convention(objc_method) (Int, Sub) -> ()
Sub.oi.setter	@$s1M3SubC2oiSivs	@convention(method) (Int, @guaranteed Sub) -> ()
Sub.oi.modify	@$s1M3SubC2oiSivM	@yield_once @convention(method) (@guaranteed Sub) -> @yields @inout Int
variable initialization expression of Sub.oo	@$s1M3SubC2ooSo5OBaseCSgvpfi	@convention(thin) () -> @owned Optional<OBase>
@objc Sub.oo.getter	@$s1M3SubC2ooSo5OBaseCSgvgTo	@convention(objc_method) (Sub) -> @autoreleased Optional<OBase>
Sub.oo.getter	@$s1M3SubC2ooSo5OBaseCSgvg	@convention(method) (@guaranteed Sub) -> @owned Optional<OBase>
@objc Sub.oo.setter	@$s1M3SubC2ooSo5OBaseCSgvsTo	@convention(objc_method) (Optional<OBase>, Sub) -> ()
Sub.oo.setter	@$s1M3SubC2ooSo5OBaseCSgvs	@convention(method) (@owned Optional<OBase>, @guaranteed Sub) -> ()
Sub.oo.modify	@$s1M3SubC2ooSo5OBaseCSgvM	@yield_once @convention(method) (@guaranteed Sub) -> @yields @inout Optional<OBase>
variable initialization expression of Sub.ow	@$s1M3SubC2owSo5OBaseCSgvpfi	@convention(thin) () -> @owned Optional<OBase>
@objc Sub.ow.getter	@$s1M3SubC2owSo5OBaseCSgvgTo	@convention(objc_method) (Sub) -> @autoreleased Optional<OBase>
Sub.ow.getter	@$s1M3SubC2owSo5OBaseCSgvg	@convention(method) (@guaranteed Sub) -> @owned Optional<OBase>
@objc Sub.ow.setter	@$s1M3SubC2owSo5OBaseCSgvsTo	@convention(objc_method) (Optional<OBase>, Sub) -> ()
Sub.ow.setter	@$s1M3SubC2owSo5OBaseCSgvs	@convention(method) (@owned Optional<OBase>, @guaranteed Sub) -> ()
Sub.ow.modify	@$s1M3SubC2owSo5OBaseCSgvM	@yield_once @convention(method) (@guaranteed Sub) -> @yields @inout Optional<OBase>
variable initialization expression of Sub.oc	@$s1M3SubC2ocyycSgvpfi	@convention(thin) () -> @owned Optional<@callee_guaranteed () -> ()>
@objc Sub.oc.getter	@$s1M3SubC2ocyycSgvgTo	@convention(objc_method) (Sub) -> @autoreleased Optional<@convention(block) () -> ()>
Sub.oc.getter	@$s1M3SubC2ocyycSgvg	@convention(method) (@guaranteed Sub) -> @owned Optional<@callee_guaranteed () -> ()>
thunk for @escaping @callee_guaranteed () -> ()	@$sIeg_IeyB_TR	@convention(c) (@inout_aliasable @block_storage @callee_guaranteed () -> ()) -> ()
@objc Sub.oc.setter	@$s1M3SubC2ocyycSgvsTo	@convention(objc_method) (Optional<@convention(block) () -> ()>, Sub) -> ()
thunk for @escaping @callee_unowned @convention(block) () -> ()	@$sIeyB_Ieg_TR	@convention(thin) (@guaranteed @convention(block) () -> ()) -> ()
Sub.oc.setter	@$s1M3SubC2ocyycSgvs	@convention(method) (@owned Optional<@callee_guaranteed () -> ()>, @guaranteed Sub) -> ()
Sub.oc.modify	@$s1M3SubC2ocyycSgvM	@yield_once @convention(method) (@guaranteed Sub) -> @yields @inout Optional<@callee_guaranteed () -> ()>
Sub.o1()	@$s1M3SubC2o1yyF	@convention(method) (@guaranteed Sub) -> ()
@objc Sub.o1()	@$s1M3SubC2o1yyFTo	@convention(objc_method) (Sub) -> ()
Sub.o2(_:_:_:_:)	@$s1M3SubC2o2yS2S_SaySiGypSo5OBaseCSgtF	@convention(method) (@guaranteed String, @guaranteed Array<Int>, @in_guaranteed Any, @guaranteed Optional<OBase>, @guaranteed Sub) -> @owned String
@objc Sub.o2(_:_:_:_:)	@$s1M3SubC2o2yS2S_SaySiGypSo5OBaseCSgtFTo	@convention(objc_method) (NSString, NSArray, AnyObject, Optional<OBase>, Sub) -> @autoreleased NSString
Sub.o3()	@$s1M3SubC2o3yyKF	@convention(method) (@guaranteed Sub) -> @error any Error
@objc Sub.o3()	@$s1M3SubC2o3yyKFTo	@convention(objc_method) (Optional<AutoreleasingUnsafeMutablePointer<Optional<NSError>>>, Sub) -> ObjCBool
_convertErrorToNSError(_:)	@$s10Foundation22_convertErrorToNSErrorySo0E0Cs0C0_pF	@convention(thin) (@guaranteed any Error) -> @owned NSError
AutoreleasingUnsafeMutablePointer.pointee.setter	@$sSA7pointeexvs	@convention(method) <τ_0_0> (@in τ_0_0, AutoreleasingUnsafeMutablePointer<τ_0_0>) -> ()
Sub.o4(_:)	@$s1M3SubC2o4ySSSiKF	@convention(method) (Int, @guaranteed Sub) -> (@owned String, @error any Error)
@objc Sub.o4(_:)	@$s1M3SubC2o4ySSSiKFTo	@convention(objc_method) (Int, Optional<AutoreleasingUnsafeMutablePointer<Optional<NSError>>>, Sub) -> @autoreleased Optional<NSString>
Sub.o5()	@$s1M3SubC2o5SiyYaF	@convention(method) @async (@guaranteed Sub) -> Int
@objc Sub.o5()	@$s1M3SubC2o5SiyYaFTo	@convention(objc_method) (@convention(block) (Int) -> (), Sub) -> ()
@objc closure #1 in Sub.o5()	@$s1M3SubC2o5SiyYaFyyYacfU_To	@convention(thin) @Sendable @async (@convention(block) (Int) -> (), Sub) -> ()
_runTaskForBridgedAsyncMethod(_:)	@$ss29_runTaskForBridgedAsyncMethodyyyyYaYbcnF	@convention(thin) (@owned @Sendable @async @callee_guaranteed () -> ()) -> ()
Sub.o6(_:)	@$s1M3SubC2o6yS2SYaKF	@convention(method) @async (@guaranteed String, @guaranteed Sub) -> (@owned String, @error any Error)
@objc Sub.o6(_:)	@$s1M3SubC2o6yS2SYaKFTo	@convention(objc_method) (NSString, @convention(block) (Optional<NSString>, Optional<NSError>) -> (), Sub) -> ()
@objc closure #1 in Sub.o6(_:)	@$s1M3SubC2o6yS2SYaKFyyYacfU_To	@convention(thin) @Sendable @async (NSString, @convention(block) (Optional<NSString>, Optional<NSError>) -> (), Sub) -> ()
Sub.o7(_:)	@$s1M3SubC2o7yyycSgSiSScF	@convention(method) (@guaranteed @callee_guaranteed (@guaranteed String) -> Int, @guaranteed Sub) -> @owned Optional<@callee_guaranteed () -> ()>
@objc Sub.o7(_:)	@$s1M3SubC2o7yyycSgSiSScFTo	@convention(objc_method) (@convention(block) (NSString) -> Int, Sub) -> @autoreleased Optional<@convention(block) () -> ()>
thunk for @escaping @callee_unowned @convention(block) (@unowned NSString) -> (@unowned Int)	@$sSo8NSStringCSiIeyByd_SSSiIeggd_TR	@convention(thin) (@guaranteed String, @guaranteed @convention(block) (NSString) -> Int) -> Int
Sub.o8(_:)	@$s1M3SubC2o8yyySo5OBaseCXEF	@convention(method) (@guaranteed @noescape @callee_guaranteed (@guaranteed OBase) -> (), @guaranteed Sub) -> ()
@objc Sub.o8(_:)	@$s1M3SubC2o8yyySo5OBaseCXEFTo	@convention(objc_method) (@convention(block) @noescape (OBase) -> (), Sub) -> ()
thunk for @callee_unowned @convention(block) (@unowned OBase) -> ()	@$sSo5OBaseCIyBy_ABIegg_TR	@convention(thin) (@guaranteed OBase, @guaranteed @convention(block) @noescape (OBase) -> ()) -> ()
Sub.copyIt()	@$s1M3SubC6copyItSo5OBaseCyF	@convention(method) (@guaranteed Sub) -> @owned OBase
@objc Sub.copyIt()	@$s1M3SubC6copyItSo5OBaseCyFTo	@convention(objc_method) (Sub) -> @owned OBase
Sub.newOne()	@$s1M3SubC6newOneSo5OBaseCyF	@convention(method) (@guaranteed Sub) -> @owned OBase
@objc Sub.newOne()	@$s1M3SubC6newOneSo5OBaseCyFTo	@convention(objc_method) (Sub) -> @owned OBase
static Sub.o9(_:)	@$s1M3SubC2o9yS2bFZ	@convention(method) (Bool, @thick Sub.Type) -> Bool
@objc static Sub.o9(_:)	@$s1M3SubC2o9yS2bFZTo	@convention(objc_method) (ObjCBool, @objc_metatype Sub.Type) -> ObjCBool
_convertObjCBoolToBool(_:)	@$s10ObjectiveC22_convertObjCBoolToBoolySbAA0cD0VF	@convention(thin) (ObjCBool) -> Bool
_convertBoolToObjCBool(_:)	@$s10ObjectiveC22_convertBoolToObjCBoolyAA0eF0VSbF	@convention(thin) (Bool) -> ObjCBool
Sub.o10(_:_:_:)	@$s1M3SubC3o10ySo6CGRectVyXlXp_10ObjectiveC8SelectorVAFtF	@convention(method) (@thick any AnyObject.Type, Selector, CGRect, @guaranteed Sub) -> CGRect
@objc Sub.o10(_:_:_:)	@$s1M3SubC3o10ySo6CGRectVyXlXp_10ObjectiveC8SelectorVAFtFTo	@convention(objc_method) (@objc_metatype any AnyObject.Type, Selector, CGRect, Sub) -> CGRect
Sub.o11(_:_:)	@$s1M3SubC3o11yySo5OBaseC_AFntF	@convention(method) (@guaranteed OBase, @owned OBase, @guaranteed Sub) -> ()
@objc Sub.o11(_:_:)	@$s1M3SubC3o11yySo5OBaseC_AFntFTo	@convention(objc_method) (@guaranteed OBase, OBase, Sub) -> ()
Sub.o12()	@$s1M3SubC3o12ACXDyF	@convention(method) (@guaranteed Sub) -> @owned Sub
@objc Sub.o12()	@$s1M3SubC3o12ACXDyFTo	@convention(objc_method) (Sub) -> @autoreleased Sub
@objc Sub.subscript.getter	@$s1M3SubCySo5OBaseCSScigTo	@convention(objc_method) (NSString, Sub) -> @autoreleased OBase
Sub.subscript.getter	@$s1M3SubCySo5OBaseCSScig	@convention(method) (@guaranteed String, @guaranteed Sub) -> @owned OBase
@objc Sub.subscript.setter	@$s1M3SubCySo5OBaseCSScisTo	@convention(objc_method) (OBase, NSString, Sub) -> ()
Sub.subscript.setter	@$s1M3SubCySo5OBaseCSScis	@convention(method) (@owned OBase, @owned String, @guaranteed Sub) -> ()
Sub.subscript.modify	@$s1M3SubCySo5OBaseCSSciM	@yield_once @convention(method) (@guaranteed String, @guaranteed Sub) -> @yields @inout OBase
Sub.dyn(_:)	@$s1M3SubC3dynyySSF	@convention(method) (@guaranteed String, @guaranteed Sub) -> ()
@objc Sub.dyn(_:)	@$s1M3SubC3dynyySSFTo	@convention(objc_method) (NSString, Sub) -> ()
Sub.__allocating_init(q:)	@$s1M3SubC1qACSS_tcfC	@convention(method) (@owned String, @thick Sub.Type) -> @owned Sub
Sub.init(q:)	@$s1M3SubC1qACSS_tcfc	@convention(method) (@owned String, @owned Sub) -> @owned Sub
@objc Sub.init(q:)	@$s1M3SubC1qACSS_tcfcTo	@convention(objc_method) (NSString, @owned Sub) -> @owned Sub
Sub.__allocating_init(name:count:)	@$s1M3SubC4name5countACSS_SitcfC	@convention(method) (@owned String, Int, @thick Sub.Type) -> @owned Sub
dynamic Sub.init(name:count:)	@$s1M3SubC4name5countACSS_SitcfcTD	@convention(method) (@owned String, Int, @owned Sub) -> @owned Sub
Sub.init(name:count:)	@$s1M3SubC4name5countACSS_Sitcfc	@convention(method) (@owned String, Int, @owned Sub) -> @owned Sub
@objc Sub.init(name:count:)	@$s1M3SubC4name5countACSS_SitcfcTo	@convention(objc_method) (NSString, Int, @owned Sub) -> @owned Sub
Sub.str(_:)	@$s1M3SubC3stryS2SF	@convention(method) (@guaranteed String, @guaranteed Sub) -> @owned String
@objc Sub.str(_:)	@$s1M3SubC3stryS2SFTo	@convention(objc_method) (NSString, Sub) -> @autoreleased NSString
Sub.plain()	@$s1M3SubC5plainyyF	@convention(method) (@guaranteed Sub) -> ()
@objc Sub.plain()	@$s1M3SubC5plainyyFTo	@convention(objc_method) (Sub) -> ()
Sub.sw(_:)	@$s1M3SubC2swyySSF	@convention(method) (@guaranteed String, @guaranteed Sub) -> ()
Sub.__deallocating_deinit	@$s1M3SubCfD	@convention(method) (@owned Sub) -> ()
@objc Sub.__ivar_destroyer	@$s1M3SubCfETo	@convention(objc_method) (Sub) -> ()
Adopt.req(_:)	@$s1M5AdoptC3reqyySSF	@convention(method) (@guaranteed String, @guaranteed Adopt) -> ()
@objc Adopt.req(_:)	@$s1M5AdoptC3reqyySSFTo	@convention(objc_method) (NSString, Adopt) -> ()
variable initialization expression of Adopt.pname	@$s1M5AdoptC5pnameSSvpfi	@convention(thin) () -> @owned String
@objc Adopt.pname.getter	@$s1M5AdoptC5pnameSSvgTo	@convention(objc_method) (Adopt) -> @autoreleased NSString
Adopt.pname.getter	@$s1M5AdoptC5pnameSSvg	@convention(method) (@guaranteed Adopt) -> @owned String
@objc Adopt.pname.setter	@$s1M5AdoptC5pnameSSvsTo	@convention(objc_method) (NSString, Adopt) -> ()
Adopt.pname.setter	@$s1M5AdoptC5pnameSSvs	@convention(method) (@owned String, @guaranteed Adopt) -> ()
Adopt.pname.modify	@$s1M5AdoptC5pnameSSvM	@yield_once @convention(method) (@guaranteed Adopt) -> @yields @inout String
Adopt.init()	@$s1M5AdoptCACycfc	@convention(method) (@owned Adopt) -> @owned Adopt
@objc Adopt.init()	@$s1M5AdoptCACycfcTo	@convention(objc_method) (@owned Adopt) -> @owned Adopt
Adopt.__deallocating_deinit	@$s1M5AdoptCfD	@convention(method) (@owned Adopt) -> ()
@objc Adopt.__ivar_destroyer	@$s1M5AdoptCfETo	@convention(objc_method) (Adopt) -> ()
useSP(_:)	@$s1M5useSPyyAA0B0_pF	@convention(thin) (@guaranteed any SP) -> ()
useURL(_:_:_:_:_:_:_:_:)	@$s1M6useURLyy10Foundation0B0V_AC4DateVAC4DataVAC9IndexPathVAC12NotificationVAC10URLRequestV12CoreGraphics7CGFloatVSo7CGPointVtF	@convention(thin) (@in_guaranteed URL, @in_guaranteed Date, @guaranteed Data, @in_guaranteed IndexPath, @in_guaranteed Notification, @in_guaranteed URLRequest, CGFloat, CGPoint) -> ()
useLib(_:)	@$s1M6useLibyy10Foundation3URLVYaKF	@convention(thin) @async (@in_guaranteed URL) -> @error any Error
default argument 1 of Data.init(contentsOf:options:)	@$s10Foundation4DataV10contentsOf7optionsAcA3URLVh_So20NSDataReadingOptionsVtKcfcfA0_	@convention(thin) () -> NSData.ReadingOptions
Data.init(contentsOf:options:)	@$s10Foundation4DataV10contentsOf7optionsAcA3URLVh_So20NSDataReadingOptionsVtKcfC	@convention(method) (@in_guaranteed URL, NSData.ReadingOptions, @thin Data.Type) -> (@owned Data, @error any Error)
URL.path.getter	@$s10Foundation3URLV4pathSSvg	@convention(method) (@in_guaranteed URL) -> @owned String
URL.init(string:)	@$s10Foundation3URLV6stringACSgSSh_tcfC	@convention(method) (@guaranteed String, @thin URL.Type) -> @out Optional<URL>
Date.init()	@$s10Foundation4DateVACycfC	@convention(method) (@thin Date.Type) -> @out Date
NSURLSession.data(from:delegate:)	@$sSo12NSURLSessionC10FoundationE4data4from8delegateAC4DataV_So13NSURLResponseCtAC3URLV_So0A12TaskDelegate_pSgtYaKF	@convention(method) @async (@in_guaranteed URL, @guaranteed Optional<any URLSessionTaskDelegate>, @guaranteed URLSession) -> (@owned Data, @owned URLResponse, @error any Error)
String.uppercased()	@$sSS10uppercasedSSyF	@convention(method) (@guaranteed String) -> @owned String
closure #1 in useLib(_:)	@$s1M6useLibyy10Foundation3URLVYaKFS2iXEfU_	@convention(thin) @substituted <τ_0_0, τ_0_1, τ_0_2> (@in_guaranteed τ_0_0) -> (@out τ_0_2, @error_indirect τ_0_1) for <Int, Never, Int>
Collection.map<A, B>(_:)	@$sSlsE3mapySayqd__Gqd__7ElementQzqd_0_YKXEqd_0_YKs5ErrorRd_0_r0_lF	@convention(method) <τ_0_0 where τ_0_0 : Collection><τ_1_0, τ_1_1 where τ_1_1 : Error> (@guaranteed @noescape @callee_guaranteed @substituted <τ_0_0, τ_0_1, τ_0_2> (@in_guaranteed τ_0_0) -> (@out τ_0_2, @error_indirect τ_0_1) for <τ_0_0.Element, τ_1_1, τ_1_0>, @in_guaranteed τ_0_0) -> (@owned Array<τ_1_0>, @error_indirect τ_1_1)
default argument 1 of print(_:separator:terminator:)	@$ss5print_9separator10terminatoryypd_S2StFfA0_	@convention(thin) () -> @owned String
default argument 2 of print(_:separator:terminator:)	@$ss5print_9separator10terminatoryypd_S2StFfA1_	@convention(thin) () -> @owned String
print(_:separator:terminator:)	@$ss5print_9separator10terminatoryypd_S2StF	@convention(thin) (@guaranteed Array<Any>, @guaranteed String, @guaranteed String) -> ()
Array.append(_:)	@$sSa6appendyyxnF	@convention(method) <τ_0_0> (@in τ_0_0, @inout Array<τ_0_0>) -> ()
static String.+ infix(_:_:)	@$sSS1poiyS2S_SStFZ	@convention(method) (@guaranteed String, @guaranteed String, @thin String.Type) -> @owned String
closure #2 in useLib(_:)	@$s1M6useLibyy10Foundation3URLVYaKFSbSi_SitXEfU0_	@convention(thin) @substituted <τ_0_0, τ_0_1> (@in_guaranteed τ_0_0, @in_guaranteed τ_0_1) -> (Bool, @error any Error) for <Int, Int>
static Int.< infix(_:_:)	@$sSi1loiySbSi_SitFZ	@convention(method) (Int, Int, @thin Int.Type) -> Bool
Sequence.sorted(by:)	@$sSTsE6sorted2bySay7ElementQzGSbAD_ADtKXE_tKF	@convention(method) <τ_0_0 where τ_0_0 : Sequence> (@guaranteed @noescape @callee_guaranteed @substituted <τ_0_0, τ_0_1> (@in_guaranteed τ_0_0, @in_guaranteed τ_0_1) -> (Bool, @error any Error) for <τ_0_0.Element, τ_0_0.Element>, @in_guaranteed τ_0_0) -> (@owned Array<τ_0_0.Element>, @error any Error)
Collection.first.getter	@$sSlsE5first7ElementQzSgvg	@convention(method) <τ_0_0 where τ_0_0 : Collection> (@in_guaranteed τ_0_0) -> @out Optional<τ_0_0.Element>
implicit closure #1 in useLib(_:)	@$s1M6useLibyy10Foundation3URLVYaKFS2i_Sitcfu_	@convention(thin) @substituted <τ_0_0, τ_0_1, τ_0_2> (@in_guaranteed τ_0_0, @in_guaranteed τ_0_1) -> (@out τ_0_2, @error any Error) for <Int, Int, Int>
static Int.+ infix(_:_:)	@$sSi1poiyS2i_SitFZ	@convention(method) (Int, Int, @thin Int.Type) -> Int
Sequence.reduce<A>(_:_:)	@$sSTsE6reduceyqd__qd___qd__qd___7ElementQztKXEtKlF	@convention(method) <τ_0_0 where τ_0_0 : Sequence><τ_1_0> (@in_guaranteed τ_1_0, @guaranteed @noescape @callee_guaranteed @substituted <τ_0_0, τ_0_1, τ_0_2> (@in_guaranteed τ_0_0, @in_guaranteed τ_0_1) -> (@out τ_0_2, @error any Error) for <τ_1_0, τ_0_0.Element, τ_1_0>, @in_guaranteed τ_0_0) -> (@out τ_1_0, @error any Error)
JSONDecoder.__allocating_init()	@$s10Foundation11JSONDecoderCACycfC	@convention(method) (@thick JSONDecoder.Type) -> @owned JSONDecoder
Data.init()	@$s10Foundation4DataVACycfC	@convention(method) (@thin Data.Type) -> @owned Data
NSNotificationName.init(_:)	@$sSo18NSNotificationNameayABSScfC	@convention(method) (@owned String, @thin NSNotification.Name.Type) -> @owned NSNotification.Name
fnc(_:_:_:)	@$s1M3fncyySaySiGSS_So5OBaseCSgtXB_A2EXCyyXBtF	@convention(thin) (@guaranteed @convention(block) @noescape (NSString, Optional<OBase>) -> @autoreleased NSArray, @convention(c) (OBase) -> @autoreleased OBase, @guaranteed @convention(block) () -> ()) -> ()
@objc cd(_:_:)	@$s1M2cdyS2i_SPys4Int8VGtFTo	@convention(c) (Int, UnsafePointer<Int8>) -> Int
cd(_:_:)	@$s1M2cdyS2i_SPys4Int8VGtF	@convention(thin) (Int, UnsafePointer<Int8>) -> Int
conv(_:)	@$s1M4convySiSSXBSiSScF	@convention(thin) (@guaranteed @callee_guaranteed (@guaranteed String) -> Int) -> @owned @convention(block) (NSString) -> Int
thunk for @escaping @callee_guaranteed (@guaranteed String) -> (@unowned Int)	@$sSSSiIeggd_So8NSStringCSiIeyByd_TR	@convention(c) (@inout_aliasable @block_storage @callee_guaranteed (@guaranteed String) -> Int, NSString) -> Int
conv2(_:)	@$s1M5conv2ySiSScSiSSXBF	@convention(thin) (@guaranteed @convention(block) (NSString) -> Int) -> @owned @callee_guaranteed (@guaranteed String) -> Int
ObjCRoot.act(_:)	@$s1M8ObjCRootC3actyyypSgF	@convention(method) (@in_guaranteed Optional<Any>, @guaranteed ObjCRoot) -> ()
@objc ObjCRoot.act(_:)	@$s1M8ObjCRootC3actyyypSgFTo	@convention(objc_method) (Optional<AnyObject>, ObjCRoot) -> ()
ObjCRoot.init()	@$s1M8ObjCRootCACycfc	@convention(method) (@owned ObjCRoot) -> @owned ObjCRoot
@objc ObjCRoot.init()	@$s1M8ObjCRootCACycfcTo	@convention(objc_method) (@owned ObjCRoot) -> @owned ObjCRoot
ObjCRoot.__deallocating_deinit	@$s1M8ObjCRootCfD	@convention(method) (@owned ObjCRoot) -> ()
OE.init(rawValue:)	@$s1M2OEO8rawValueACSgSi_tcfC	@convention(method) (Int, @thin OE.Type) -> Optional<OE>
OE.rawValue.getter	@$s1M2OEO8rawValueSivg	@convention(method) (OE) -> Int
protocol witness for static Equatable.== infix(_:_:) in conformance OE	@$s1M2OEOSQAASQ2eeoiySbx_xtFZTW	@convention(witness_method: Equatable) (@in_guaranteed OE, @in_guaranteed OE, @thick OE.Type) -> Bool
%1                                             // user: %4	@$ss2eeoiySbx_xtSYRzSQ8RawValueRpzlF	@convention(thin) <τ_0_0 where τ_0_0 : RawRepresentable, τ_0_0.RawValue : Equatable> (@in_guaranteed τ_0_0, @in_guaranteed τ_0_0) -> Bool
protocol witness for Hashable.hashValue.getter in conformance OE	@$s1M2OEOSHAASH9hashValueSivgTW	@convention(witness_method: Hashable) (@in_guaranteed OE) -> Int
RawRepresentable<>.hashValue.getter	@$sSYsSHRzSH8RawValueSYRpzrlE04hashB0Sivg	@convention(method) <τ_0_0 where τ_0_0 : Hashable, τ_0_0 : RawRepresentable, τ_0_0.RawValue : Hashable> (@in_guaranteed τ_0_0) -> Int
protocol witness for Hashable.hash(into:) in conformance OE	@$s1M2OEOSHAASH4hash4intoys6HasherVz_tFTW	@convention(witness_method: Hashable) (@inout Hasher, @in_guaranteed OE) -> ()
RawRepresentable<>.hash(into:)	@$sSYsSHRzSH8RawValueSYRpzrlE4hash4intoys6HasherVz_tF	@convention(method) <τ_0_0 where τ_0_0 : Hashable, τ_0_0 : RawRepresentable, τ_0_0.RawValue : Hashable> (@inout Hasher, @in_guaranteed τ_0_0) -> ()
protocol witness for Hashable._rawHashValue(seed:) in conformance OE	@$s1M2OEOSHAASH13_rawHashValue4seedS2i_tFTW	@convention(witness_method: Hashable) (Int, @in_guaranteed OE) -> Int
RawRepresentable<>._rawHashValue(seed:)	@$sSYsSHRzSH8RawValueSYRpzrlE08_rawHashB04seedS2i_tF	@convention(method) <τ_0_0 where τ_0_0 : Hashable, τ_0_0 : RawRepresentable, τ_0_0.RawValue : Hashable> (Int, @in_guaranteed τ_0_0) -> Int
protocol witness for RawRepresentable.init(rawValue:) in conformance OE	@$s1M2OEOSYAASY8rawValuexSg03RawC0Qz_tcfCTW	@convention(witness_method: RawRepresentable) (@in Int, @thick OE.Type) -> @out Optional<OE>
protocol witness for RawRepresentable.rawValue.getter in conformance OE	@$s1M2OEOSYAASY8rawValue03RawC0QzvgTW	@convention(witness_method: RawRepresentable) (@in_guaranteed OE) -> @out Int
Usage.e(_:)	@$s1M5UsageC1eyAA2OEOAFF	@convention(method) (OE, @guaranteed Usage) -> OE
@objc Usage.e(_:)	@$s1M5UsageC1eyAA2OEOAFFTo	@convention(objc_method) (OE, Usage) -> OE
Usage.u(_:_:)	@$s1M5UsageC1uy10Foundation4DataVAE3URLV_AE4DateVSgtF	@convention(method) (@in_guaranteed URL, @in_guaranteed Optional<Date>, @guaranteed Usage) -> @owned Data
@objc Usage.u(_:_:)	@$s1M5UsageC1uy10Foundation4DataVAE3URLV_AE4DateVSgtFTo	@convention(objc_method) (NSURL, Optional<NSDate>, Usage) -> @autoreleased NSData
static URL._unconditionallyBridgeFromObjectiveC(_:)	@$s10Foundation3URLV36_unconditionallyBridgeFromObjectiveCyACSo5NSURLCSgFZ	@convention(method) (@guaranteed Optional<NSURL>, @thin URL.Type) -> @out URL
static Date._unconditionallyBridgeFromObjectiveC(_:)	@$s10Foundation4DateV36_unconditionallyBridgeFromObjectiveCyACSo6NSDateCSgFZ	@convention(method) (@guaranteed Optional<NSDate>, @thin Date.Type) -> @out Date
Data._bridgeToObjectiveC()	@$s10Foundation4DataV19_bridgeToObjectiveCSo6NSDataCyF	@convention(method) (@guaranteed Data) -> @owned NSData
Usage.cp(_:_:_:)	@$s1M5UsageC2cpySo8NSObjectCSo8NSStringC_ShySSGSDySSypGtF	@convention(method) (@guaranteed NSString, @guaranteed Set<String>, @guaranteed Dictionary<String, Any>, @guaranteed Usage) -> @owned NSObject
@objc Usage.cp(_:_:_:)	@$s1M5UsageC2cpySo8NSObjectCSo8NSStringC_ShySSGSDySSypGtFTo	@convention(objc_method) (NSString, NSSet, NSDictionary, Usage) -> @autoreleased NSObject
static Set._unconditionallyBridgeFromObjectiveC(_:)	@$sSh10FoundationE36_unconditionallyBridgeFromObjectiveCyShyxGSo5NSSetCSgFZ	@convention(method) <τ_0_0 where τ_0_0 : Hashable> (@guaranteed Optional<NSSet>, @thin Set<τ_0_0>.Type) -> @owned Set<τ_0_0>
static Dictionary._unconditionallyBridgeFromObjectiveC(_:)	@$sSD10FoundationE36_unconditionallyBridgeFromObjectiveCySDyxq_GSo12NSDictionaryCSgFZ	@convention(method) <τ_0_0, τ_0_1 where τ_0_0 : Hashable> (@guaranteed Optional<NSDictionary>, @thin Dictionary<τ_0_0, τ_0_1>.Type) -> @owned Dictionary<τ_0_0, τ_0_1>
Usage.init()	@$s1M5UsageCACycfc	@convention(method) (@owned Usage) -> @owned Usage
@objc Usage.init()	@$s1M5UsageCACycfcTo	@convention(objc_method) (@owned Usage) -> @owned Usage
Usage.__deallocating_deinit	@$s1M5UsageCfD	@convention(method) (@owned Usage) -> ()
blkuse(_:)	@$s1M6blkuseyySo3BlkCYaKF	@convention(thin) @async (@guaranteed Blk) -> @error any Error
closure #1 in blkuse(_:)	@$s1M6blkuseyySo3BlkCYaKFS2S_SbtcfU_	@convention(thin) (@guaranteed String, Bool) -> @owned String
thunk for @escaping @callee_guaranteed (@guaranteed String, @unowned Bool) -> (@owned String)	@$sSSSbSSIeggyo_So8NSStringCSbABSgIeyByya_TR	@convention(c) (@inout_aliasable @block_storage @callee_guaranteed (@guaranteed String, Bool) -> @owned String, NSString, Bool) -> @autoreleased Optional<NSString>
thunk for @escaping @callee_unowned @convention(block) (@unowned NSString) -> ()	@$sSo8NSStringCIeyBy_SSIegg_TR	@convention(thin) (@guaranteed String, @guaranteed @convention(block) (NSString) -> ()) -> ()
thunk for @escaping @callee_unowned @convention(block) () -> (@autoreleased NSString?)	@$sSo8NSStringCSgIeyBa_SSIego_TR	@convention(thin) (@guaranteed @convention(block) () -> @autoreleased Optional<NSString>) -> @owned String
@objc completion handler block implementation for @escaping @callee_unowned @convention(block) @Sendable (@unowned NSString, @unowned Bool) -> () with result type (String, Bool)	@$sSo8NSStringCSbIeyBhyy_SS_SbtTz_	@convention(c) @Sendable (@inout_aliasable @block_storage Any, NSString, Bool) -> ()
mt1(_:)	@$s1M3mt1yAA3KM1CmycAA3KM2CmycF	@convention(thin) (@guaranteed @callee_guaranteed () -> @thick KM2.Type) -> @owned @callee_guaranteed () -> @thick KM1.Type
mt2(_:)	@$s1M3mt2yyAA3KM2CSgcyAA3KM1CSgcF	@convention(thin) (@guaranteed @callee_guaranteed (@guaranteed Optional<KM1>) -> ()) -> @owned @callee_guaranteed (@guaranteed Optional<KM2>) -> ()
mt3(_:)	@$s1M3mt3yAA3KM1CSgSgycADycF	@convention(thin) (@guaranteed @callee_guaranteed () -> @owned KM1) -> @owned @callee_guaranteed () -> @owned Optional<Optional<KM1>>
thunk for @escaping @callee_guaranteed () -> (@owned KM1)	@$s1M3KM1CIego_ACSgSgIego_TR	@convention(thin) (@guaranteed @callee_guaranteed () -> @owned KM1) -> @owned Optional<Optional<KM1>>
mt4(_:)	@$s1M3mt4yAA3KM1CSgSgycAEycF	@convention(thin) (@guaranteed @callee_guaranteed () -> @owned Optional<KM1>) -> @owned @callee_guaranteed () -> @owned Optional<Optional<KM1>>
thunk for @escaping @callee_guaranteed () -> (@owned KM1?)	@$s1M3KM1CSgIego_ADSgIego_TR	@convention(thin) (@guaranteed @callee_guaranteed () -> @owned Optional<KM1>) -> @owned Optional<Optional<KM1>>
mt5(_:)	@$s1M3mt5yyAA3KM1CzKcyADzcF	@convention(thin) (@guaranteed @callee_guaranteed (@inout KM1) -> ()) -> @owned @callee_guaranteed (@inout KM1) -> @error any Error
mt6(_:)	@$s1M3mt6yyycyyYbcF	@convention(thin) (@guaranteed @Sendable @callee_guaranteed () -> ()) -> @owned @callee_guaranteed () -> ()
KM1.deinit	@$s1M3KM1Cfd	@convention(method) (@guaranteed KM1) -> @owned Builtin.NativeObject
KM1.__deallocating_deinit	@$s1M3KM1CfD	@convention(method) (@owned KM1) -> ()
KM1.__allocating_init()	@$s1M3KM1CACycfC	@convention(method) (@thick KM1.Type) -> @owned KM1
KM1.init()	@$s1M3KM1CACycfc	@convention(method) (@owned KM1) -> @owned KM1
KM2.__allocating_init()	@$s1M3KM2CACycfC	@convention(method) (@thick KM2.Type) -> @owned KM2
KM2.init()	@$s1M3KM2CACycfc	@convention(method) (@owned KM2) -> @owned KM2
KM2.deinit	@$s1M3KM2Cfd	@convention(method) (@guaranteed KM2) -> @owned Builtin.NativeObject
KM2.__deallocating_deinit	@$s1M3KM2CfD	@convention(method) (@owned KM2) -> ()
KOpts.init(rawValue:)	@$sSo5KOptsV8rawValueABSu_tcfC	@convention(method) (UInt, @thin KOpts.Type) -> KOpts
@nonobjc OBase.init()	@$sSo5OBaseCABycfcTO	@convention(method) (@owned OBase) -> @owned OBase
@nonobjc OBase.init(name:count:)	@$sSo5OBaseC4name5countABSS_SitcfcTO	@convention(method) (@owned String, Int, @owned OBase) -> @owned OBase
@nonobjc OBase.init(path:)	@$sSo5OBaseC4pathABSS_tKcfcTO	@convention(method) (@owned String, @owned OBase) -> (@owned OBase, @error any Error)
~= infix<A>(_:_:)	@$ss2teoiySbx_xtSQRzlF	@convention(thin) <τ_0_0 where τ_0_0 : Equatable> (@in_guaranteed τ_0_0, @in_guaranteed τ_0_0) -> Bool
unsafeBitCast<A, B>(_:to:)	@$ss13unsafeBitCast_2toq_x_q_mtr0_lF	@convention(thin) <τ_0_0, τ_0_1> (@in_guaranteed τ_0_0, @thick τ_0_1.Type) -> @out τ_0_1
protocol witness for _ObjectiveCBridgeable._bridgeToObjectiveC() in conformance KName	@$sSo5KNameas21_ObjectiveCBridgeableSCsACP09_bridgeToB1C01_B5CTypeQzyFTW	@convention(witness_method: _ObjectiveCBridgeable) (@in_guaranteed KName) -> @owned NSString
_SwiftNewtypeWrapper<>._bridgeToObjectiveC()	@$ss20_SwiftNewtypeWrapperPss21_ObjectiveCBridgeable8RawValueRpzrlE09_bridgeToD1CAD_01_D5CTypeQZyF	@convention(method) <τ_0_0 where τ_0_0 : _SwiftNewtypeWrapper, τ_0_0.RawValue : _ObjectiveCBridgeable> (@in_guaranteed τ_0_0) -> @owned τ_0_0.RawValue._ObjectiveCType
protocol witness for static _ObjectiveCBridgeable._forceBridgeFromObjectiveC(_:result:) in conformance KName	@$sSo5KNameas21_ObjectiveCBridgeableSCsACP016_forceBridgeFromB1C_6resulty01_B5CTypeQz_xSgztFZTW	@convention(witness_method: _ObjectiveCBridgeable) (@guaranteed NSString, @inout Optional<KName>, @thick KName.Type) -> ()
static _SwiftNewtypeWrapper<>._forceBridgeFromObjectiveC(_:result:)	@$ss20_SwiftNewtypeWrapperPss21_ObjectiveCBridgeable8RawValueRpzrlE016_forceBridgeFromD1C_6resultyAD_01_D5CTypeQZ_xSgztFZ	@convention(method) <τ_0_0 where τ_0_0 : _SwiftNewtypeWrapper, τ_0_0.RawValue : _ObjectiveCBridgeable> (@guaranteed τ_0_0.RawValue._ObjectiveCType, @inout Optional<τ_0_0>, @thick τ_0_0.Type) -> ()
protocol witness for static _ObjectiveCBridgeable._conditionallyBridgeFromObjectiveC(_:result:) in conformance KName	@$sSo5KNameas21_ObjectiveCBridgeableSCsACP024_conditionallyBridgeFromB1C_6resultSb01_B5CTypeQz_xSgztFZTW	@convention(witness_method: _ObjectiveCBridgeable) (@guaranteed NSString, @inout Optional<KName>, @thick KName.Type) -> Bool
static _SwiftNewtypeWrapper<>._conditionallyBridgeFromObjectiveC(_:result:)	@$ss20_SwiftNewtypeWrapperPss21_ObjectiveCBridgeable8RawValueRpzrlE024_conditionallyBridgeFromD1C_6resultSbAD_01_D5CTypeQZ_xSgztFZ	@convention(method) <τ_0_0 where τ_0_0 : _SwiftNewtypeWrapper, τ_0_0.RawValue : _ObjectiveCBridgeable> (@guaranteed τ_0_0.RawValue._ObjectiveCType, @inout Optional<τ_0_0>, @thick τ_0_0.Type) -> Bool
protocol witness for static _ObjectiveCBridgeable._unconditionallyBridgeFromObjectiveC(_:) in conformance KName	@$sSo5KNameas21_ObjectiveCBridgeableSCsACP026_unconditionallyBridgeFromB1Cyx01_B5CTypeQzSgFZTW	@convention(witness_method: _ObjectiveCBridgeable) (@guaranteed Optional<NSString>, @thick KName.Type) -> @out KName
static _SwiftNewtypeWrapper<>._unconditionallyBridgeFromObjectiveC(_:)	@$ss20_SwiftNewtypeWrapperPss21_ObjectiveCBridgeable8RawValueRpzrlE026_unconditionallyBridgeFromD1CyxAD_01_D5CTypeQZSgFZ	@convention(method) <τ_0_0 where τ_0_0 : _SwiftNewtypeWrapper, τ_0_0.RawValue : _ObjectiveCBridgeable> (@guaranteed Optional<τ_0_0.RawValue._ObjectiveCType>, @thick τ_0_0.Type) -> @out τ_0_0
protocol witness for _ObjectiveCBridgeable._bridgeToObjectiveC() in conformance NSNotificationName	@$sSo18NSNotificationNameas21_ObjectiveCBridgeableSCsACP09_bridgeToC1C01_C5CTypeQzyFTW	@convention(witness_method: _ObjectiveCBridgeable) (@in_guaranteed NSNotification.Name) -> @owned NSString
protocol witness for static _ObjectiveCBridgeable._forceBridgeFromObjectiveC(_:result:) in conformance NSNotificationName	@$sSo18NSNotificationNameas21_ObjectiveCBridgeableSCsACP016_forceBridgeFromC1C_6resulty01_C5CTypeQz_xSgztFZTW	@convention(witness_method: _ObjectiveCBridgeable) (@guaranteed NSString, @inout Optional<NSNotification.Name>, @thick NSNotification.Name.Type) -> ()
protocol witness for static _ObjectiveCBridgeable._conditionallyBridgeFromObjectiveC(_:result:) in conformance NSNotificationName	@$sSo18NSNotificationNameas21_ObjectiveCBridgeableSCsACP024_conditionallyBridgeFromC1C_6resultSb01_C5CTypeQz_xSgztFZTW	@convention(witness_method: _ObjectiveCBridgeable) (@guaranteed NSString, @inout Optional<NSNotification.Name>, @thick NSNotification.Name.Type) -> Bool
protocol witness for static _ObjectiveCBridgeable._unconditionallyBridgeFromObjectiveC(_:) in conformance NSNotificationName	@$sSo18NSNotificationNameas21_ObjectiveCBridgeableSCsACP026_unconditionallyBridgeFromC1Cyx01_C5CTypeQzSgFZTW	@convention(witness_method: _ObjectiveCBridgeable) (@guaranteed Optional<NSString>, @thick NSNotification.Name.Type) -> @out NSNotification.Name
protocol witness for RawRepresentable.init(rawValue:) in conformance KName	@$sSo5KNameaSYSCSY8rawValuexSg03RawC0Qz_tcfCTW	@convention(witness_method: RawRepresentable) (@in String, @thick KName.Type) -> @out Optional<KName>
protocol witness for RawRepresentable.rawValue.getter in conformance KName	@$sSo5KNameaSYSCSY8rawValue03RawC0QzvgTW	@convention(witness_method: RawRepresentable) (@in_guaranteed KName) -> @out String
KName.rawValue.getter	@$sSo5KNamea8rawValueSSvg	@convention(method) (@guaranteed KName) -> @owned String
protocol witness for _HasCustomAnyHashableRepresentation._toCustomAnyHashable() in conformance KName	@$sSo5KNameas35_HasCustomAnyHashableRepresentationSCsACP03_tocdE0s0dE0VSgyFTW	@convention(witness_method: _HasCustomAnyHashableRepresentation) (@in KName) -> @out Optional<AnyHashable>
_SwiftNewtypeWrapper<>._toCustomAnyHashable()	@$ss20_SwiftNewtypeWrapperPsSHRzSH8RawValueSYRpzrlE20_toCustomAnyHashables0hI0VSgyF	@convention(method) <τ_0_0 where τ_0_0 : Hashable, τ_0_0 : _SwiftNewtypeWrapper, τ_0_0.RawValue : Hashable> (@in τ_0_0) -> @out Optional<AnyHashable>
protocol witness for RawRepresentable.init(rawValue:) in conformance NSNotificationName	@$sSo18NSNotificationNameaSYSCSY8rawValuexSg03RawD0Qz_tcfCTW	@convention(witness_method: RawRepresentable) (@in String, @thick NSNotification.Name.Type) -> @out Optional<NSNotification.Name>
NSNotificationName.init(rawValue:)	@$sSo18NSNotificationNamea8rawValueABSS_tcfC	@convention(method) (@owned String, @thin NSNotification.Name.Type) -> @owned NSNotification.Name
protocol witness for RawRepresentable.rawValue.getter in conformance NSNotificationName	@$sSo18NSNotificationNameaSYSCSY8rawValue03RawD0QzvgTW	@convention(witness_method: RawRepresentable) (@in_guaranteed NSNotification.Name) -> @out String
NSNotificationName.rawValue.getter	@$sSo18NSNotificationNamea8rawValueSSvg	@convention(method) (@guaranteed NSNotification.Name) -> @owned String
protocol witness for _HasCustomAnyHashableRepresentation._toCustomAnyHashable() in conformance NSNotificationName	@$sSo18NSNotificationNameas35_HasCustomAnyHashableRepresentationSCsACP03_todeF0s0eF0VSgyFTW	@convention(witness_method: _HasCustomAnyHashableRepresentation) (@in NSNotification.Name) -> @out Optional<AnyHashable>
protocol witness for Hashable.hashValue.getter in conformance KName	@$sSo5KNameaSHSCSH9hashValueSivgTW	@convention(witness_method: Hashable) (@in_guaranteed KName) -> Int
_SwiftNewtypeWrapper<>.hashValue.getter	@$ss20_SwiftNewtypeWrapperPsSHRzSH8RawValueSYRpzrlE04hashE0Sivg	@convention(method) <τ_0_0 where τ_0_0 : Hashable, τ_0_0 : _SwiftNewtypeWrapper, τ_0_0.RawValue : Hashable> (@in_guaranteed τ_0_0) -> Int
protocol witness for Hashable.hash(into:) in conformance KName	@$sSo5KNameaSHSCSH4hash4intoys6HasherVz_tFTW	@convention(witness_method: Hashable) (@inout Hasher, @in_guaranteed KName) -> ()
_SwiftNewtypeWrapper<>.hash(into:)	@$ss20_SwiftNewtypeWrapperPsSHRzSH8RawValueSYRpzrlE4hash4intoys6HasherVz_tF	@convention(method) <τ_0_0 where τ_0_0 : Hashable, τ_0_0 : _SwiftNewtypeWrapper, τ_0_0.RawValue : Hashable> (@inout Hasher, @in_guaranteed τ_0_0) -> ()
protocol witness for Hashable._rawHashValue(seed:) in conformance KName	@$sSo5KNameaSHSCSH13_rawHashValue4seedS2i_tFTW	@convention(witness_method: Hashable) (Int, @in_guaranteed KName) -> Int
_SwiftNewtypeWrapper<>._rawHashValue(seed:)	@$ss20_SwiftNewtypeWrapperPsSHRzSH8RawValueSYRpzrlE08_rawHashE04seedS2i_tF	@convention(method) <τ_0_0 where τ_0_0 : Hashable, τ_0_0 : _SwiftNewtypeWrapper, τ_0_0.RawValue : Hashable> (Int, @in_guaranteed τ_0_0) -> Int
protocol witness for Hashable.hashValue.getter in conformance NSNotificationName	@$sSo18NSNotificationNameaSHSCSH9hashValueSivgTW	@convention(witness_method: Hashable) (@in_guaranteed NSNotification.Name) -> Int
protocol witness for Hashable.hash(into:) in conformance NSNotificationName	@$sSo18NSNotificationNameaSHSCSH4hash4intoys6HasherVz_tFTW	@convention(witness_method: Hashable) (@inout Hasher, @in_guaranteed NSNotification.Name) -> ()
protocol witness for Hashable._rawHashValue(seed:) in conformance NSNotificationName	@$sSo18NSNotificationNameaSHSCSH13_rawHashValue4seedS2i_tFTW	@convention(witness_method: Hashable) (Int, @in_guaranteed NSNotification.Name) -> Int
protocol witness for static Equatable.== infix(_:_:) in conformance KName	@$sSo5KNameaSQSCSQ2eeoiySbx_xtFZTW	@convention(witness_method: Equatable) (@in_guaranteed KName, @in_guaranteed KName, @thick KName.Type) -> Bool
protocol witness for static Equatable.== infix(_:_:) in conformance NSNotificationName	@$sSo18NSNotificationNameaSQSCSQ2eeoiySbx_xtFZTW	@convention(witness_method: Equatable) (@in_guaranteed NSNotification.Name, @in_guaranteed NSNotification.Name, @thick NSNotification.Name.Type) -> Bool

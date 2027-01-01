import Darwin

nonisolated(unsafe) var capturedSignal: Int32 = 0
nonisolated(unsafe) var capturedVecSignal: Int32 = 0

func checkUnionFnPtrInit() -> String {
    let u1 = __sigaction_u(__sa_handler: { capturedSignal = $0 })
    u1.__sa_handler?(15)
    let afterClosure = capturedSignal

    let u2 = __sigaction_u(__sa_handler: SIG_IGN)
    let typedNil: (@convention(c) (Int32) -> Void)? = nil
    let u3 = __sigaction_u(__sa_handler: typedNil)
    let u4 = __sigaction_u(__sa_handler: Optional<@convention(c) (Int32) -> Void>.none)
    let u5 = __sigaction_u(__sa_sigaction: Optional<@convention(c) (Int32, UnsafeMutablePointer<__siginfo>?, UnsafeMutableRawPointer?) -> Void>.none)

    let cb: (@convention(c) (Int32) -> Void)? = { capturedSignal = $0 + 100 }
    let u6 = __sigaction_u(__sa_handler: cb)
    u6.__sa_handler?(5)
    let afterVar = capturedSignal

    let v = sigvec(sv_handler: { capturedVecSignal = $0 }, sv_mask: 3, sv_flags: 1)
    v.sv_handler?(9)

    let uNil = __sigaction_u(__sa_handler: nil)
    let uSigNil = __sigaction_u(__sa_sigaction: nil)
    var uAssign = __sigaction_u(__sa_handler: SIG_IGN)
    uAssign.__sa_handler = nil
    let vNil = sigvec(sv_handler: nil, sv_mask: 0, sv_flags: 0)
    var vAssign = sigvec(sv_handler: SIG_IGN, sv_mask: 0, sv_flags: 0)
    vAssign.sv_handler = nil

    return "\(afterClosure) \(u2.__sa_handler != nil) \(u3.__sa_handler == nil) \(u4.__sa_handler == nil) \(u5.__sa_sigaction == nil) \(afterVar) \(capturedVecSignal) \(v.sv_mask) \(v.sv_flags) \(uNil.__sa_handler == nil) \(uSigNil.__sa_sigaction == nil) \(uAssign.__sa_handler == nil) \(vNil.sv_handler == nil) \(vAssign.sv_handler == nil)"
}

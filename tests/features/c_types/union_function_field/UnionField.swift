import Darwin

nonisolated(unsafe) var lastSignal: Int32 = 0

private func recordSignal(_ sig: Int32) {
    lastSignal = sig
}

private func mutateHandler(_ slot: inout (@convention(c) (Int32) -> Void)?) {
    slot = recordSignal
}

func checkUnionFunctionField() -> String {
    var sa = sigaction()
    let initiallyNil = sa.__sigaction_u.__sa_handler == nil

    sa.__sigaction_u.__sa_handler = recordSignal
    let setNonNil = sa.__sigaction_u.__sa_handler != nil
    let rvalueCopy = sa
    let rvalueNonNil = rvalueCopy.__sigaction_u.__sa_handler != nil

    lastSignal = 0
    sa.__sigaction_u.__sa_handler?(15)
    let calledDirect = lastSignal

    sa.__sigaction_u.__sa_handler = SIG_DFL
    let afterReset = sa.__sigaction_u.__sa_handler == nil

    lastSignal = 0
    mutateHandler(&sa.__sigaction_u.__sa_handler)
    sa.__sigaction_u.__sa_handler?(30)
    let calledInout = lastSignal

    return "\(initiallyNil) \(setNonNil) \(rvalueNonNil) \(calledDirect) \(afterReset) \(calledInout)"
}

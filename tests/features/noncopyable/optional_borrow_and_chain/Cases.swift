struct Handle: ~Copyable {
    let code: Int32
    var isOpen: Bool

    init(_ code: Int32) {
        self.code = code
        self.isOpen = true
    }

    func value() -> Int32 { code }

    consuming func close() -> Int32 {
        let out = code
        self.isOpen = false
        return out
    }
}

func consumeHandle(_ handle: consuming Handle) -> Int32 {
    handle.close()
}

func takeForcedInClosure(_ opt: consuming Handle?) -> Int32 {
    let run: (consuming Handle?) -> Int32 = { item in
        consumeHandle(item!)
    }
    return run(opt)
}

func readForced(_ opt: borrowing Handle?) -> Int32 {
    opt!.value()
}

func readLocalForced() -> Int32 {
    let opt: Handle? = Handle(7)
    return opt!.value()
}

func chainBorrowing(_ opt: borrowing Handle?) -> Int32? {
    opt?.value()
}

func chainConsumingField(_ opt: consuming Handle?) -> Int32? {
    opt?.code
}

func chainConsumingMethod(_ opt: consuming Handle?) -> Int32? {
    opt?.value()
}

func chainConsumingArray(_ a: consuming Handle?, _ b: consuming Handle?) -> [Int32?] {
    [a?.code, b?.code]
}

func runAll() {
    print(takeForcedInClosure(Handle(1)))
    print(readForced(Handle(2)))
    print(readLocalForced())
    print(chainBorrowing(Handle(3)) ?? -1)
    print(chainBorrowing(nil) ?? -1)
    print(chainConsumingField(Handle(4)) ?? -1)
    print(chainConsumingMethod(Handle(5)) ?? -1)
    let list = chainConsumingArray(Handle(6), nil)
    print(list[0] ?? -1, list[1] ?? -1)
}

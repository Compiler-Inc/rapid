import CounterAtomics

func run() {
    var x: Int32 = 10
    var exp: Int32 = 10
    let ok1 = casAtomic(&x, &exp, 25)
    let v1 = loadAtomic(&x)
    storeAtomic(&x, 99)
    let v2 = loadAtomic(&x)

    var p: UnsafeRawPointer? = nil
    var expP: UnsafeRawPointer? = nil
    let sentinel = UnsafeRawPointer(bitPattern: 0x1234)!
    let ok2 = casAtomic(&p, &expP, sentinel)
    let v3 = loadAtomic(&p)
    print(ok1, v1, v2, ok2, v3 == sentinel)
}

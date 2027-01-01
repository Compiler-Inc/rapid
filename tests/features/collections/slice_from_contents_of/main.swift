let buf = UnsafeMutableBufferPointer<Int>.allocate(capacity: 6)
defer { buf.deallocate() }
buf.initialize(repeating: 0)

let i1 = sliceInit(buf, 1, 5, [10, 20, 30])
print("init", i1, Array(buf))

let i2 = sliceUpdate(buf, 2, 6, [200, 300, 400])
print("upd", i2, Array(buf))

let src = UnsafeMutableBufferPointer<Int>.allocate(capacity: 2)
defer { src.deallocate() }
_ = src.initialize(fromContentsOf: [7, 8])
let i3 = sliceMoveInit(buf, 0, 2, src)
print("minit", i3, Array(buf))

_ = src.initialize(fromContentsOf: [91, 92])
let i4 = sliceMoveInitSlice(buf, 4, 6, src[0..<2])
print("minit_s", i4, Array(buf))

_ = src.initialize(fromContentsOf: [55, 66])
let i5 = sliceMoveUpdate(buf, 1, 3, src)
print("mupd", i5, Array(buf))

let raw = UnsafeMutableRawBufferPointer.allocate(byteCount: MemoryLayout<Int>.stride * 4, alignment: MemoryLayout<Int>.alignment)
defer { raw.deallocate() }
_ = src.initialize(fromContentsOf: [111, 222])
let typed = sliceRawMove(raw, MemoryLayout<Int>.stride, MemoryLayout<Int>.stride * 3, src)
print("raw", typed.count, typed[0], typed[1])

let wt = Wrap<Target>(x: 5)
print("target", wt.makeDirect().v, wt.makeDotInit().v, wt.makeViaAlias().v, wt.readTag())

let wb = Wrap<Box<String>>(x: 0)
print("box", wb.makeBox("hi").v, wb.makeBoxDotInit("yo").v)

let wf = Wrap<(Int) -> Int>(x: 40)
print("fn", wf.invokeFn { $0 + 2 })

let wc = Wrap<Adder>(x: 40)
print("call", wc.invokeCallable(Adder(add: 5)))

let wa = Wrap<[Int]>(x: 9)
print("arr", wa.makeArray())

let wi = Wrap<Int>(x: 123)
print("int", wi.makeInt())

print(sizes())
print([MemoryLayout<Box<P.Type>>.size, MemoryLayout<Choice<P.Type>>.size, MemoryLayout<Mixed<P.Type>>.size, MemoryLayout<Plain>.size])
let box = makeBox()
print(box.x, box.b, box.x.init().n)
let pair = makePair()
print(pair.x.0, pair.x.1, pair.b)
print(read(makeMixed()), read(Mixed<P.Type>(own: P.self, pair: (P.self, 1), held: nil, kind: P.Type.self, last: 2)))
let mixed = makeMixed()
print(mixed.own == nil, mixed.pair.1, mixed.held == nil, mixed.last)
for has in [true, false] {
    let p = makePlain(has)
    print(read(p), p.maybe == nil, p.pair.0 == nil, p.pair.1, p.last)
}
print(choices().map { read($0) }, read(.b(P.self)), read(.c))
for c in choices() { if case .a(let t) = c { print(t) } }
print(lists())
print(passes())
print(holds())
print(names(), captured()() == nil)

let v = Values()
v.counter.n += 1; v.whole += 2; v.pair.0 = 9; v.list.append(3)
print(v.counter.n, v.whole, v.text, v.pair, v.list, v.once, v.once, v.add(4), v.ready.n)
v.maybe = nil; v.twice = nil
print(v.maybe as Any, v.twice as Any, v.unset as Any, v.missing as Any, v.missing as Any, v.made, v.choice, v.failed as Any)
v.twice = .some(nil)
print(v.twice as Any)

var p = Plain()
p.a = 5
print(p.c, p.b, p.d, MemoryLayout<Plain>.size)

let w = Watched()
w.v = 6; w.v += 1; w.w += "r"
print(w.log)

let o = Owner()
print(o.part.twice, o.m)

let d = Derived()
d.x = 5
let b: Base = d
b.name += "z"
print(b.x, b.name)

let n = Named()
n.h["a"]! += 1
print(n.q, n.h)

func run<T: Goes>(_ t: T) -> String { var t = t; t.go(); return t.name }
print(run(Going()), Box("m").pair)

let s = Screen()
s.counter.n += 1; s.taps += 1
print(s.counter.n, s.taps)
s.tapped()
print(s.taps)

func local(_ n: Int) -> String {
    var made = 0
    func make(_ x: Int) -> Int { made += 1; return x }
    lazy var a = make(n) + 1
    lazy var b = [a, 2]
    if n > 3 { b.append(a) }
    lazy var c: String = "\(b)"
    return "\(made) \(c) \(a) \(made)"
}
print(local(1), local(5))
let inside = { (n: Int) -> Int in lazy var q = n * 2; lazy var r = [q]; if n > 1 { r.append(1) }; return r.reduce(0, +) }
print(inside(1), inside(4))

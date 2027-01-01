class Base {}
class Sub: Base {
    let n: Int
    init(_ n: Int) { self.n = n }
}

struct Wrapper<B> {
    let base: B
    func bind<T>(setter: @escaping (B, T) -> Void, value: T) {
        setter(base, value)
    }
}

let s = Sub(7)
var out = 0
let w = Wrapper(base: s)
w.bind(setter: { (control: Sub, v: Int) in
    out = control.n + v
}, value: 5)
print(out)

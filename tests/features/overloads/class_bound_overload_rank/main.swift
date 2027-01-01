class Leaf {
    var flag = false
    func flip() { flag = true }
}

class Holder {
    var leaf = Leaf()
}

func prop<R, V>(_ kp: ReferenceWritableKeyPath<R, V>) -> (@escaping (V) -> Void) -> (R) -> Void where V: AnyObject {
    { update in { root in update(root[keyPath: kp]) } }
}

func prop<R, V>(_ kp: ReferenceWritableKeyPath<R, V>) -> (@escaping (inout V) -> Void) -> (R) -> Void {
    { update in { root in update(&root[keyPath: kp]) } }
}

func apply<S, A>(_ setter: (@escaping (inout A) -> Void) -> (S) -> Void, _ fn: @escaping (inout A) -> Void) -> (S) -> Void where S: AnyObject {
    setter(fn)
}

func apply<S, A>(_ setter: (@escaping (A) -> Void) -> (S) -> Void, _ fn: @escaping (A) -> Void) -> (S) -> Void where S: AnyObject, A: AnyObject {
    setter(fn)
}

let h = Holder()
let f = apply(prop(\Holder.leaf)) { $0.flip() }
f(h)
print(h.leaf.flag)

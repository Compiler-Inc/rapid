protocol Context {
    var required: Bool { get }
}

protocol Tag {
    var label: String { get }
}

struct Core: Context {
    let required: Bool
}

struct Extra: Tag {
    let label: String
}

class Base {
    let value: Int
    init(_ value: Int) { self.value = value }
}

final class Sub: Base {
    override init(_ value: Int) { super.init(value) }
}

enum Schema {
    case single(Core)
    case pair(Core, Extra)
    case ref(Bool)
    case node(Sub)
}

func isRequired(_ s: Schema) -> Bool {
    switch s {
    case .single(let c as Context),
         .pair(let c as Context, _):
        return c.required
    case .ref(let flag):
        return flag
    case .node(let b as Base):
        return b.value > 0
    }
}

func describe(_ s: Schema) -> String {
    switch s {
    case .single(let c as Any):
        return "single:\((c as! Core).required)"
    case .pair(let a as Context, let b as Tag):
        return "pair:\(a.required):\(b.label)"
    case .ref(let flag):
        return "ref:\(flag)"
    case .node(let b as Base):
        return "node:\(b.value)"
    }
}

print(isRequired(.single(Core(required: true))))
print(isRequired(.pair(Core(required: false), Extra(label: "x"))))
print(isRequired(.ref(true)))
print(isRequired(.node(Sub(3))))
print(describe(.single(Core(required: false))))
print(describe(.pair(Core(required: true), Extra(label: "ok"))))
print(describe(.node(Sub(7))))

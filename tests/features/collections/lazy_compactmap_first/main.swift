struct Prop: Equatable {
    let label: String
    let value: Int
    static func forms(_ p: Prop) -> [Prop] { [p] }
}
struct Node {
    let props: [Prop]
    let deps: [Prop]
    let edges: [Int]
    let isFill: Bool
}
struct Graph {
    let nodes: [Node]
    let callers: [(caller: Int, edge: Int)?]
    func binds(_ property: Prop, whereCallDeclaresFills call: Int, variant: Int) -> Bool {
        let scopes = sequence(first: (binder: call, variant: variant, built: Int?.none)) { binder, variant, _ in
            callers[variant].map { caller, _ in (binder: caller, variant: caller, built: binder) }
        }
        return scopes.lazy.compactMap { binder, _, built -> Bool? in
            if let (decl, declared) = nodes[binder].edges.lazy.filter({ !nodes[$0].isFill }).compactMap({ d in nodes[d].props.first.map { (d, $0) } }).first(where: { $0.1.label == property.label }) {
                decl != built && Prop.forms(declared).contains(property)
            } else if binder != call, let declared = nodes[binder].deps.lazy.map({ $0 }).first(where: { $0.label == property.label }) {
                Prop.forms(declared).contains(property)
            } else {
                nil
            }
        }.first ?? false
    }
}
let g = Graph(nodes: [Node(props: [Prop(label: "a", value: 1)], deps: [], edges: [0], isFill: false)], callers: [nil])
print(g.binds(Prop(label: "a", value: 1), whereCallDeclaresFills: 0, variant: 0))

let seq = sequence(first: 0) { $0 < 3 ? $0 + 1 : nil }
let firstHit: Int? = seq.lazy.compactMap { $0 > 1 ? $0 : nil }.first
print(firstHit ?? -1)

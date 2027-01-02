// Writable/ReferenceWritable/subscript/optional-chain keypaths + @dynamicMemberLookup
@dynamicMemberLookup
struct Store {
    var data: [String: Int]
    subscript(dynamicMember key: String) -> Int {
        get { data[key] ?? 0 }
        set { data[key] = newValue }
    }
    var items: [Int] = [10, 20, 30]
}

final class Node {
    var value: Int
    var next: Node?
    init(_ v: Int, _ next: Node? = nil) { self.value = v; self.next = next }
}

func bump<Root>(_ root: inout Root, _ kp: WritableKeyPath<Root, Int>, by delta: Int) {
    root[keyPath: kp] += delta
}

var st = Store(data: ["alpha": 5])
let kpSub: WritableKeyPath<Store, Int> = \.items[1]
bump(&st, kpSub, by: 7)
let kpDyn: WritableKeyPath<Store, Int> = \.alpha
bump(&st, kpDyn, by: 10)
print("items=\(st.items) alpha=\(st.alpha) missing=\(st.nope)")

let n = Node(1, Node(2, Node(3)))
let kpNext: KeyPath<Node, Int?> = \.next?.next?.value
print("deep=\(n[keyPath: kpNext] ?? -1)")
let kpVal: ReferenceWritableKeyPath<Node, Int> = \.value
n[keyPath: kpVal] = 99
print("root=\(n.value) tail=\(n.next?.next?.value ?? -1)")
let kpRefDict: KeyPath<Node, Int?> = \.next?.value
print("mid=\(n[keyPath: kpRefDict] ?? -1)")
print("sameKP=\(kpSub == \.items[1])")

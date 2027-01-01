protocol NodeProtocol: Sendable {
    var tag: Int { get }
}

struct ParentNode: NodeProtocol {
    var tag: Int
    var child: ChildNode?
}

struct ChildNode: NodeProtocol {
    var tag: Int
}

protocol SlotData: Sendable {
    associatedtype Parent: NodeProtocol
    associatedtype Child: NodeProtocol
    var parent: Parent { get }
    var newChild: Child { get }
    func readTag() -> Int
}

enum Edit: Sendable {
    struct OptionalSlot<Parent: NodeProtocol, Child: NodeProtocol>: SlotData {
        let parent: Parent
        let newChild: Child
        let keyPath: WritableKeyPath<Parent, Child?> & Sendable

        func readTag() -> Int {
            let kp: WritableKeyPath<Parent, Child?> = keyPath
            if let old = parent[keyPath: kp] {
                return old.tag
            }
            var copy = parent
            copy[keyPath: kp] = newChild
            return copy[keyPath: kp]!.tag
        }
    }

    case replace(data: any SlotData)
}

func runEdit() -> Int {
    let p = ParentNode(tag: 1, child: nil)
    let c = ChildNode(tag: 42)
    let slot = Edit.OptionalSlot(parent: p, newChild: c, keyPath: \.child)
    let edit = Edit.replace(data: slot)
    if case let .replace(data) = edit {
        return data.readTag()
    }
    return 0
}

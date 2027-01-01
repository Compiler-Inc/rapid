protocol NodeBase {
    init?(_ other: some NodeBase)
}

extension NodeBase {
    func matches<S: NodeBase>(_ kind: S.Type) -> Bool {
        return self.converted(to: kind) != nil
    }

    func matches(_ kind: Self.Type) -> Bool {
        return true
    }

    func converted<S: NodeBase>(to kind: S.Type) -> S? {
        return S.init(self)
    }

    func converted(to kind: Self.Type) -> Self? {
        return self
    }

    func require<S: NodeBase>(_ kind: S.Type) -> S {
        return self.converted(to: S.self)!
    }

    func require(_ kind: Self.Type) -> Self {
        return self
    }
}

protocol SubNode: NodeBase {}

extension SubNode {
    func matches<S: SubNode>(_ kind: S.Type) -> Bool {
        return self.converted(to: kind) != nil
    }

    func converted<S: SubNode>(to kind: S.Type) -> S? {
        return S.init(self)
    }

    func require<S: SubNode>(_ kind: S.Type) -> S {
        return self.converted(to: S.self)!
    }
}

struct AlphaNode: SubNode {
    let tag: Int

    init(tag: Int) {
        self.tag = tag
    }

    init?(_ other: some NodeBase) {
        guard let alpha = other as? AlphaNode else { return nil }
        self = alpha
    }
}

struct BetaNode: SubNode {
    let tag: Int

    init(tag: Int) {
        self.tag = tag
    }

    init?(_ other: some NodeBase) {
        guard let beta = other as? BetaNode else { return nil }
        self = beta
    }
}

func runSelfVsGenericMetatype() -> String {
    let a = AlphaNode(tag: 7)
    func check<T: NodeBase, U: NodeBase>(_ node: T, as target: U.Type) -> Bool {
        node.matches(target)
    }
    func unwrap<T: NodeBase, U: NodeBase>(_ node: T, as target: U.Type) -> U {
        node.require(target)
    }
    let m1 = check(a, as: AlphaNode.self)
    let m2 = check(a, as: BetaNode.self)
    let u = unwrap(a, as: AlphaNode.self)
    let same = a.matches(AlphaNode.self)
    return "\(m1) \(m2) \(u.tag) \(same)"
}

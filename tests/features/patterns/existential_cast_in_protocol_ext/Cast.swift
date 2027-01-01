protocol BaseProto {
    var id: Int { get }
}

protocol SubProto: BaseProto {
    var tag: Int { get }
}

struct Item: SubProto {
    let id: Int
    let tag: Int
}

extension BaseProto {
    func extractTag(_ box: any BaseProto) -> Int? {
        switch Optional(box) {
        case var sub as SubProto & BaseProto:
            let kept = sub
            sub = kept
            return sub.tag
        default:
            return nil
        }
    }
}

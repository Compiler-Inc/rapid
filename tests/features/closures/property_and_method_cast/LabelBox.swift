import Foundation

protocol LabelSource {
    func value(for key: Int) -> String?
}

final class LabelBox: LabelSource {
    var value: String!

    init(_ value: String?) {
        self.value = value
    }

    func value(for key: Int) -> String? {
        "key:\(key)"
    }
}

func bridgedValue(_ box: LabelBox) -> String {
    if let current = box.value as NSString? {
        return current.replacingCharacters(in: NSRange(location: 0, length: 0), with: "ok:")
    }
    return "nil"
}

func methodValues(_ box: LabelBox) -> String {
    let fn: (Int) -> String? = box.value
    let optFn: ((Int) -> String?)? = box.value
    return "\(fn(1) ?? "")|\(optFn?(2) ?? "")"
}

func anyValue(_ box: LabelBox) -> String {
    let any: Any = box.value as Any
    return any as? String ?? "other"
}

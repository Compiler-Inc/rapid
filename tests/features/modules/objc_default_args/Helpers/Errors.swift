import Foundation

extension NSError {
    @objc public static func makeError(
        info: [AnyHashable: Any]?,
        note: String? = nil,
        flag: Bool = false
    ) -> NSError {
        NSError(domain: note ?? "base", code: flag ? 2 : 1, userInfo: nil)
    }

    @objc public static func makeComputed(
        info: [AnyHashable: Any]?,
        note: String? = (["a": "alt"]["a"]),
        flag: Bool = false
    ) -> NSError {
        NSError(domain: note ?? "none", code: flag ? 4 : 3, userInfo: nil)
    }
}

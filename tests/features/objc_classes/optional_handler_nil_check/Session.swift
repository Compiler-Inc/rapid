import Foundation

@objc public protocol SessionObserver: AnyObject {
    @objc optional func reviseFailure(
        forSession session: ManagedSession,
        originalError: Error,
        completion: @escaping (Error?) -> Void
    )
}

public final class ManagedSession: NSObject {
    @objc public weak var observer: SessionObserver?

    public func handleFailure(_ error: Error?) -> String {
        var result = "none"
        if let error = error, let observer = self.observer, observer.reviseFailure != nil {
            let isNil = observer.reviseFailure == nil
            let revNotNil = nil != observer.reviseFailure
            observer.reviseFailure?(forSession: self, originalError: error) { updated in
                let finalErr = (updated ?? error) as NSError
                result = "\(isNil) \(revNotNil) \(finalErr.domain):\(finalErr.code)"
            }
        } else if let observer = self.observer {
            result = "missing \(observer.reviseFailure == nil) \(observer.reviseFailure != nil)"
        }
        return result
    }
}

final class SilentObserver: NSObject, SessionObserver {}

final class RevisingObserver: NSObject, SessionObserver {
    func reviseFailure(
        forSession session: ManagedSession,
        originalError: Error,
        completion: @escaping (Error?) -> Void
    ) {
        let base = originalError as NSError
        completion(NSError(domain: base.domain, code: base.code + 10, userInfo: nil))
    }
}

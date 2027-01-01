import Foundation

final class TaskWorker: NSObject, RefinedTaskHandler {
    @objc(performTask:completionHandler:)
    func performTask(_ request: NSMutableURLRequest?, completionHandler handler: @escaping (Swift.Error?) -> Void) {
        if request == nil {
            handler(NSError(domain: "work", code: 7, userInfo: nil))
        } else {
            handler(nil)
        }
    }
}

func run() {
    let worker = TaskWorker()
    let req = NSMutableURLRequest(url: URL(string: "https://example.invalid")!)
    callBaseHandler(worker, req) { err in print("base", err == nil) }
    callBaseHandler(worker, nil) { err in print("base-nil", (err as NSError?)?.code ?? 0) }
    callRefinedHandler(worker, req) { err in print("refined", err == nil) }
}

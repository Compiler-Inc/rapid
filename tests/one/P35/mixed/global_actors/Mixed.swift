import Foundation
class Mixed: NSObject {
    @objc
    @MainActor
    func
    one() { seen("one") }
    @objc func none() { seen("none") }
    @Other @objc func other() { seen("other") }
    @MainActor @objc var v = 1
    @MainActor @preconcurrency @objc func pre() { seen("pre") }
}

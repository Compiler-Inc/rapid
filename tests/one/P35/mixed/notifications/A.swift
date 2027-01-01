import Foundation
extension Notification.Name { static let changed = Notification.Name("changed") }
final class Listener: NSObject {
    var got: [String] = []
    override init() {
        super.init()
        NotificationCenter.default.addObserver(self, selector: #selector(changed(_:)), name: .changed, object: nil)
    }
    deinit { NotificationCenter.default.removeObserver(self); print("gone") }
    @objc private func changed(_ n: Notification) { got.append((n.userInfo?["k"] as? String) ?? "-") }
}
func run() {
    let l = Listener()
    NotificationCenter.default.post(name: .changed, object: nil, userInfo: ["k": "v"])
    NotificationCenter.default.post(name: .changed, object: nil)
    print(l.got)
}

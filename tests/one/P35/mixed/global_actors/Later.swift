import Foundation
@MainActor class Later: NSObject {
    @objc func later() async { seen("later") }
    @objc func laterNumber() async throws -> Int { seen("later number"); return 5 }
}

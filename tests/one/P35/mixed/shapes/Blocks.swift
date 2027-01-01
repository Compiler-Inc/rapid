import Foundation
class Blocks: NSObject { @objc var block: (() -> Void)?; @objc var with: (Int) -> String = { "\($0)" }; @objc func run(_ f: @escaping (String) -> Void) { f("run") } }

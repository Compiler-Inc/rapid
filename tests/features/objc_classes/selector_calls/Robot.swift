import Foundation

final class Robot: NSObject {
    private(set) var position = 10
    private(set) var log: [String] = []

    @objc func forward() {
        position += 7
        log.append("forward")
    }

    @objc func say(_ words: String) {
        log.append("say " + words)
    }

    @objc(jumpWithHeight:label:)
    func jump(height: NSNumber, label: String) {
        position += height.intValue
        log.append("jump \(label) \(height.intValue)")
    }

    @objc func currentName() -> String {
        return "robot at \(position)"
    }

    func hidden() {
        log.append("hidden")
    }
}

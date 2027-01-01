import Foundation

struct Remote {
    let target: NSObject

    func press(_ selector: Selector) -> Bool {
        guard target.responds(to: selector) else { return false }
        _ = target.perform(selector)
        return true
    }

    func ask(_ selector: Selector) -> String? {
        return target.perform(selector)?.takeUnretainedValue() as? String
    }

    static var forward: Selector { #selector(Robot.forward) }
    static var say: Selector { #selector(Robot.say(_:)) }
    static var jump: Selector { #selector(Robot.jump(height:label:)) }
    static var name: Selector { #selector(Robot.currentName) }
}

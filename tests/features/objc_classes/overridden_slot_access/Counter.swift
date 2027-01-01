import Foundation

open class Counter: NSObject {
    private var stored: Int? = 7

    public final var current: Int? { stored }
    public final func set(_ n: Int) { stored = n }

    open func score() -> Int { current ?? -1 }
}

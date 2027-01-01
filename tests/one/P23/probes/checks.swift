// Where stock code asks at run time whether it runs on the right executor.
import Foundation
import Dispatch
protocol Plain { func run(); var size: Int { get } }
@MainActor final class A: @preconcurrency Plain { func run() { }; var size: Int { 1 } }
@MainActor final class B: NSObject { @objc func tap() { }; @objc var level = 1; @objc func load() async -> Int { 2 } }
@MainActor func closures(_ v: NSObject, _ xs: [Int]) {
    DispatchQueue.main.async { v.description.count.words.forEach { _ in } }
    NotificationCenter.default.addObserver(forName: .init("x"), object: nil, queue: nil) { _ in }
    _ = xs.map { $0 + 1 }
    let c: @Sendable () -> Void = { }
    c()
    let t = Timer.scheduledTimer(withTimeInterval: 1, repeats: false) { _ in }
    t.invalidate()
    (xs as NSArray).enumerateObjects { _, _, _ in }
}
@MainActor func local() { func inner() { }; inner(); let k: () -> Void = { inner() }; k() }
actor Z { @objc func no() { }; func f(_ xs: NSArray) { xs.enumerateObjects { _, _, _ in _ = self } } }

import Foundation

extension Counter {
    @objc func localFunction(_ n: Int) -> Int {
        func more(_ x: Int) -> Int { x + n }
        return more(total())
    }
    @objc func closure(_ n: Int) -> Int {
        let more = { (x: Int) -> Int in x * n }
        return more(total())
    }
}

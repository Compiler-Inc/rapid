import Foundation

extension Counter {
    @objc func twice() -> Int { total() * 2 }
    @objc dynamic func addTwo() { add(1); add(1) }
    @objc(sumOf:and:) func sum(_ a: Int, _ b: Int) -> Int { a + b + total() }
    @objc fileprivate func hidden() -> Int { 40 + total() }
    func callsHidden() -> Int { hidden() }
    @objc func same(_ other: Counter?) -> Counter? { other }
}

extension Plain {
    @objc func six() -> Int { five() + 1 }
}

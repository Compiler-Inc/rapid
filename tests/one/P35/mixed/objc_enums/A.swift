import Foundation
@objc enum Kind: Int { case small, big = 5, odd }
@objc protocol Kinds { func take(_ k: Kind) -> Kind }
class Holder: NSObject, Kinds {
    @objc var kind = Kind.small
    @objc func take(_ k: Kind) -> Kind { let old = kind; kind = k; return old }
}
func run() {
    let h = Holder()
    print(h.take(.big).rawValue, h.kind.rawValue, Kind(rawValue: 6) == .odd, Kind(rawValue: 9) == nil)
    let k: Kinds = h
    print(k.take(.odd) == .big, h.value(forKey: "kind") as! Int)
    switch h.kind { case .small: print("s"); case .big: print("b"); case .odd: print("o") }
}

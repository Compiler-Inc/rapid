import Foundation

/* The lists of a class are named after it with a word in front, and a class may have that whole name. */
@objc protocol Named { func named() }
@objc(Thing) class Thing: NSObject {}
@objc(CLASS_METHODS_Thing) class Methods: NSObject {}
@objc(PROPERTIES_Thing) class Values: NSObject {}
@objc(PROTOCOLS_Thing) class Lists2: NSObject {}
extension Methods { @objc func b() { print("b") } }
extension Values { @objc func c() { print("c") } }
extension Lists2 { @objc func d() { print("d") } }
extension Thing: Named { func named() { print("named") }; @objc static func made() { print("made") }; @objc var size: Int { 5 } }

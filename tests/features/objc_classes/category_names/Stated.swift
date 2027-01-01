import Foundation

/* A category may state the name of the module, or one that a category without a name gets. */

class First: NSObject {}
@objc(M) extension First { @objc func one() { print("one") } }
extension First { @objc func two() { print("two") } }
extension First { @objc func three() { print("three") } }

class Last: NSObject {}
extension Last { @objc func one() { print("one") } }
extension Last { @objc func two() { print("two") } }
@objc(M) extension Last { @objc func three() { print("three") } }

class Numbered: NSObject {}
@objc(M1) extension Numbered { @objc func one() { print("one") } }
extension Numbered { @objc func two() { print("two") } }
extension Numbered { @objc func three() { print("three") } }

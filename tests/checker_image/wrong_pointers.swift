import Foundation
func f(_ p: UnsafePointer<Int32>) {}
func g(_ p: UnsafeMutablePointer<CChar>) {}
func h(_ p: @autoclosure () -> UnsafePointer<CChar>) {}
f("a")
g("a")
h("a")
let o: UnsafeMutablePointer<CChar>? = nil
_ = strlen(o)

import Foundation
import Helpers

func run() {
    let e1 = NSError.makeError(info: nil)
    let e2 = NSError.makeError(info: nil, note: "x", flag: true)
    let e3 = NSError.makeComputed(info: nil)
    print(e1.domain, e1.code)
    print(e2.domain, e2.code)
    print(e3.domain, e3.code)
}

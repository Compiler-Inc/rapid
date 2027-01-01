import Foundation

let plain: NSString = "plain", core: CFString = plain
print(unwrapped(core), orElse(nil, core), orElse("b", core), pair(plain))

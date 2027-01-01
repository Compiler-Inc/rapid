import Foundation
func say(_ s: String) { print(s) }
class Bye: NSObject { let name: String; var kids: [Bye] = []; weak var up: Bye?; init(name: String) { self.name = name; super.init() }; deinit { say("bye " + name) } }

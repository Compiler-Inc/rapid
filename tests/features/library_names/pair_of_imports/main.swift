import SwiftUI

let camera = makeCamera()
print(camera.isAutomatic(), camera.isSame())
let picked = Picked()
picked.add("a")
picked.add("b")
print(picked.names(), picked.items.map { $0.isKnown })
print(Screen.zoom())
print(isWarm(warm()), isWarm(.blue), corner() == .topLeading)

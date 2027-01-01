import Foundation

let panel = await MainActor.run { Panel() }
print("panel \(await panel.read())")
let listener = await MainActor.run { Listener() }
print("hits \(await listener.listenAndPost())")

import Foundation
import MapKit

let pin = Pin(title: "here")
print(shown(pin), shown(Pin(title: nil)))
print(pin.conforms(to: MKAnnotation.self), pin.value(forKey: "title") as? String ?? "?")
let watcher: any NSFilePresenter = Watcher("/tmp/a")
print(watcher.presentedItemURL?.path ?? "-", watcher.presentedItemOperationQueue.name == nil)
print(properties(MKAnnotation.self))
print(properties(NSFilePresenter.self))

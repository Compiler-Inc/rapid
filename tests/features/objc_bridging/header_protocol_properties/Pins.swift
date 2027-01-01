import Foundation
import MapKit

final class Pin: NSObject, MKAnnotation {
    var coordinate = CLLocationCoordinate2D(latitude: 1, longitude: 2)
    let title: String?
    init(title: String?) { self.title = title }
}
final class Watcher: NSObject, NSFilePresenter {
    let presentedItemURL: URL?
    let presentedItemOperationQueue = OperationQueue()
    init(_ path: String) { presentedItemURL = URL(fileURLWithPath: path) }
}
func shown(_ pin: any MKAnnotation) -> String {
    "\(pin.coordinate.latitude) \(pin.title.map { $0 ?? "-" } ?? "none") \(pin.subtitle == nil)"
}
func properties(_ p: Protocol) -> [String] {
    var count: UInt32 = 0
    guard let list = protocol_copyPropertyList(p, &count) else { return [] }
    defer { free(list) }
    return (0..<Int(count)).map {
        String(cString: property_getName(list[$0])) + " " + String(cString: property_getAttributes(list[$0])!)
    }.sorted()
}

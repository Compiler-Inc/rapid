import MapKit

/// A header can name a `static inline` C function as a Swift property: `getter:MKMapRect.minX(self:)`.
/// Reading it lowers the C body through the property's declaration; `isEmpty` also calls `isNull`,
/// another inline C property getter, inside its own C body.
func describe(_ rect: MKMapRect) -> String {
    "\(rect.minX) \(rect.minY) \(rect.midX) \(rect.midY) \(rect.maxX) \(rect.maxY) \(rect.width) \(rect.height) \(rect.isNull) \(rect.isEmpty)"
}

func checkBoxes() -> [String] {
    let normal = MKMapRect(origin: MKMapPoint(x: 10, y: 20), size: MKMapSize(width: 30, height: 40))
    let flat = MKMapRect(origin: MKMapPoint(x: 5, y: 6), size: MKMapSize(width: 0, height: 12))
    let thin = MKMapRect(origin: MKMapPoint(x: 5, y: 6), size: MKMapSize(width: 8, height: 0))
    let empty = MKMapRect.null
    return [describe(normal), describe(flat), describe(thin), "\(empty.isNull) \(empty.isEmpty)"]
}

func closureChecks() -> [Bool] {
    let rect = MKMapRect(origin: MKMapPoint(x: 2, y: 4), size: MKMapSize(width: 6, height: 8))
    let readWidth: (MKMapRect) -> Double = { $0.width }
    let readEmpty: (MKMapRect) -> Bool = { $0.isEmpty }
    let readNull: (MKMapRect) -> Bool = { $0.isNull }
    return [readWidth(rect) == 6, !readEmpty(rect), !readNull(rect), readEmpty(.null), readNull(.null)]
}

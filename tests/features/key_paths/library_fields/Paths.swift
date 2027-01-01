import Foundation

func paths() {
    let link = \AttributeScopes.FoundationAttributes.link
    print(link == \AttributeScopes.FoundationAttributes.link, link.hashValue == (\AttributeScopes.FoundationAttributes.link).hashValue)
    let some: [AnyKeyPath] = [\URLRequest.timeoutInterval, \Date.timeIntervalSince1970, \DateComponents.year, \Locale.identifier,
                              \Measurement<UnitLength>.value, \Measurement<UnitLength>.unit, \Date.timeIntervalSince1970]
    print(some.count, Set(some).count, Date(timeIntervalSince1970: 4)[keyPath: \.timeIntervalSince1970])
    var length = Measurement(value: 2, unit: UnitLength.meters)
    length[keyPath: \.value] += 1
    print(length.value, [length].map(\.unit) == [UnitLength.meters])
    var day = DateComponents()
    day[keyPath: \.year] = 5
    print(day.year as Any)
}

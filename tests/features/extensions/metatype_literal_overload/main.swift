protocol Marker { static var number: Int { get } }
struct Input: Marker { static let number = 1 }
struct Output: Marker { static let number = 2 }

extension Array where Element == Input.Type? {
    func compactMap(_ transform: (Input.Type?) -> Input.Type?) -> [Marker.Type] {
        transform(self[0]) == nil ? [] : [Output.self]
    }
}

let markers: [Marker.Type] = [Input.self, nil].compactMap { $0 }
print(markers.map { $0.number })

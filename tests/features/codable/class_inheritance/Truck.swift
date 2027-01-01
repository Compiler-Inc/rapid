import Foundation

final class Truck: Vehicle {
    var load: Double
    var trailer: String?

    private enum CodingKeys: String, CodingKey {
        case load
        case trailer
    }

    init(name: String, load: Double, trailer: String?) {
        self.load = load
        self.trailer = trailer
        super.init(wheels: 6, name: name)
    }

    required init(from decoder: any Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        load = try container.decode(Double.self, forKey: .load)
        trailer = try container.decodeIfPresent(String.self, forKey: .trailer)
        try super.init(from: decoder)
    }

    override func encode(to encoder: any Encoder) throws {
        try super.encode(to: encoder)
        var container = encoder.container(keyedBy: CodingKeys.self)
        try container.encode(load, forKey: .load)
        try container.encodeIfPresent(trailer, forKey: .trailer)
    }

    override func summary() -> String {
        return super.summary() + " \(load) \(trailer ?? "no trailer")"
    }
}

func vehicleText(_ vehicle: Vehicle) throws -> String {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    return String(decoding: try encoder.encode(vehicle), as: UTF8.self)
}

func vehicle(from text: String) throws -> Vehicle {
    return try JSONDecoder().decode(Vehicle.self, from: Data(text.utf8))
}

func truck(from text: String) throws -> Truck {
    return try JSONDecoder().decode(Truck.self, from: Data(text.utf8))
}

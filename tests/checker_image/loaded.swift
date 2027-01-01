import Other
func note(_ x: Double) { Log.main.error("one") }
let radians = { (degrees: Double) in degrees * .pi / 180 }(3)
let parts = Place().name.components(separatedBy: ",")
let ends: [Place?] = []
let first = ends.first??.name
let count = ends.first??.name.count ?? 0
struct Point: Codable {
    let x: Int
    init(from decoder: any Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        x = try values.decode(Int.self, forKey: .x)
    }
}

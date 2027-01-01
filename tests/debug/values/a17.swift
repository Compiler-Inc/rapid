let limit = 10
var level = 3
struct Config { static let name = "cfg"; static var hits = 0 }
@main struct M { static func main() { Config.hits += limit + level; print(Config.name, Config.hits) } }

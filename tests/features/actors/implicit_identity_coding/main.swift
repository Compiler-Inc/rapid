import Distributed
import Foundation

struct LocalState { var count = 41 }

distributed actor Entry {
    typealias ActorSystem = LocalTestingDistributedActorSystem
    var state = LocalState()
}

func roundTrip<T: Codable>(_ value: T, using system: LocalTestingDistributedActorSystem) throws -> T {
    let data = try JSONEncoder().encode(value)
    let decoder = JSONDecoder()
    decoder.userInfo[.actorSystemKey] = system
    return try decoder.decode(T.self, from: data)
}

let system = LocalTestingDistributedActorSystem()
let item = Entry(actorSystem: system)
let decoded = try roundTrip(item, using: system)
print(item.id == decoded.id)
print(try JSONEncoder().encode(item) == JSONEncoder().encode(item.id))

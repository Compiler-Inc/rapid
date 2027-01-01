enum Level: String, LosslessStringConvertible {
    case info, notice, debug
    init?(_ description: String) { self.init(rawValue: description) }
    var description: String { self.rawValue }
}

struct Env: Equatable {
    static let production = Env()
    @dynamicMemberLookup struct Store {
        let values: [String: String]
        subscript<T: LosslessStringConvertible>(dynamicMember key: String) -> T? {
            values[key].flatMap { T($0) }
        }
        subscript(dynamicMember key: String) -> String? {
            values[key]
        }
    }
    static let process = Store(values: ["LOG_LEVEL": "debug"])
    static let empty = Store(values: [:])
}

func pick(_ env: Env, _ explicit: Level?, _ store: Env.Store) -> Level {
    explicit ?? store.LOG_LEVEL ?? (env == .production ? .notice : .info)
}

print(pick(.production, nil, Env.process))
print(pick(.production, nil, Env.empty))
print(pick(.production, .info, Env.process))

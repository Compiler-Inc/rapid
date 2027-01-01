import Foundation

struct Editor {
    let object: NSObject

    func text(_ key: String) -> String {
        switch object.value(forKey: key) {
        case let text as String:
            return "text " + text
        case let number as NSNumber:
            return "number " + number.stringValue
        case nil:
            return "nothing"
        default:
            return "object"
        }
    }

    func apply(_ changes: [(key: String, value: Any?)]) {
        for change in changes {
            object.setValue(change.value, forKey: change.key)
        }
    }

    func has(_ key: String) -> Bool {
        return object.responds(to: NSSelectorFromString(key))
    }
}

func moonTitle(of planet: Planet) -> String? {
    return planet.value(forKeyPath: #keyPath(Planet.moon.title)) as? String
}

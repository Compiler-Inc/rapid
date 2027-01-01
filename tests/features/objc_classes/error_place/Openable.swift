import Foundation

@objc protocol Openable {
    @objc(openWithError:name:) func open(name: String) throws
    @objc(knock:then:error:) func knock(_ name: String, then: () -> Void) throws
    @objc(turn:error:times:) func turn(_ name: String, times: Int) throws
}

extension Door: Openable {}

/// Takes the names, and with them the places, from the protocol.
class Gate: NSObject, Openable {
    func open(name: String) throws {
        if name == "jam" { throw Jammed() }
        print("gate", name)
    }

    func knock(_ name: String, then: () -> Void) throws {
        if name == "jam" { throw Jammed() }
        then()
    }

    func turn(_ name: String, times: Int) throws {
        if times < 0 { throw Jammed() }
        print("gate", name, times)
    }
}

class Portal: Gate {
    override func open(name: String) throws {
        print("portal")
        try super.open(name: name)
    }
}

func use(_ door: any Openable, _ name: String) -> String {
    do {
        try door.open(name: name)
        try door.knock(name) { print("knocked", name) }
        try door.turn(name, times: 2)
        try door.turn(name, times: -2)
        return "all"
    } catch {
        return "stopped \((error as NSError).code)"
    }
}

func useGeneric<T: Openable>(_ door: T, _ name: String) -> String {
    do {
        try door.open(name: name)
        try door.turn(name, times: 3)
        return "all"
    } catch {
        return "stopped \((error as NSError).code)"
    }
}

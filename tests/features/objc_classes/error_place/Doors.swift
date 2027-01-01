import Foundation

struct Jammed: Error, CustomNSError {
    var errorCode: Int { 7 }
}

/// The selector says where Objective-C gives room for the error.
class Door: NSObject {
    var log: [String] = []

    func note(_ text: String) throws {
        if text == "jam" { throw Jammed() }
        log.append(text)
    }

    @objc(openWithError:name:) func open(name: String) throws { try note(name) }
    @objc(error:shut:) func shut(name: String) throws { try note(name) }
    @objc(turn:error:times:) func turn(_ name: String, times: Int) throws { try note("\(name) \(times)"); if times < 0 { throw Jammed() } }
    @objc(knock:then:error:) func knock(_ name: String, then: () -> Void) throws { try note(name); then() }
    @objc(paintError:red:green:) func paint(red: Int, green: Double) throws { try note("\(red) \(green)") }
    @objc(lockError:error:) func lock(_ name: String) throws { try note(name) }
    @objc(slamError:) func slam() throws { try note("jam") }
    @objc(sizeWithError:name:) class func size(name: String) throws { if name == "jam" { throw Jammed() } }

    // These say nothing: the error stands in front of the closures at the end.
    @objc(hang:name:) func hang(name: String) throws { try note(name) }
    @objc(pushWitherror:name:) func push(name: String) throws { try note(name) }
    @objc(pullErrors:name:) func pull(name: String) throws { try note(name) }
    @objc(swing:Error:) func swing(name: String) throws { try note(name) }
    @objc(ring:b:c:) func ring(_ name: String, then: (() -> Void)?) throws { try note(name); then?() }
}

class HeavyDoor: Door {
    override func open(name: String) throws {
        log.append("heavy")
        try super.open(name: name)
    }

    @objc(knock:then:error:) override func knock(_ name: String, then: () -> Void) throws {
        log.append("dull")
        try super.knock(name, then: then)
    }
}

class Key: NSObject {
    let name: String

    @objc(initWithError:name:) init(name: String) throws {
        if name == "jam" { throw Jammed() }
        self.name = name
    }
}

final class SpareKey: Key {
    override init(name: String) throws { try super.init(name: "spare " + name) }
}

extension Key {
    @objc(cutError:times:) func cut(times: Int) throws { if times > 3 { throw Jammed() } }
}

final class Shelf: FileManager, @unchecked Sendable {
    override func contentsOfDirectory(atPath path: String) throws -> [String] {
        if path == "jam" { throw Jammed() }
        return [path, "shelf"]
    }
}

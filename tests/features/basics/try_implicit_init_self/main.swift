public final class FinalMaker {
    public let value: Int

    public static func make(_ value: Int) throws -> Self {
        try .init(value: value)
    }

    internal init(value: Int) throws {
        self.value = value
    }
}

public class OpenMaker {
    public let value: Int

    public static func make(_ value: Int) throws -> Self {
        try .init(value: value)
    }

    public required init(value: Int) throws {
        self.value = value
    }
}

public final class SubMaker: OpenMaker {
    public required init(value: Int) throws {
        try super.init(value: value + 100)
    }
}

let a = try FinalMaker.make(7)
let b = try SubMaker.make(5)
print(a.value, type(of: b), b.value)

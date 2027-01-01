enum TagError: Error {
    case stop
    case other
}

protocol FlaggedError: Error {
    var flagged: Bool { get }
}

struct CustomFlagError: FlaggedError {
    let flagged: Bool
}

extension Error {
    var isStop: Bool {
        do {
            throw self
        } catch TagError.stop {
            return true
        } catch let err as FlaggedError {
            return err.flagged
        } catch {
            return false
        }
    }
}

print(TagError.stop.isStop)
print(TagError.other.isStop)
print(CustomFlagError(flagged: true).isStop)
print(CustomFlagError(flagged: false).isStop)

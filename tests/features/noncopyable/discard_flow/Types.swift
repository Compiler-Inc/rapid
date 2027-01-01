struct FlowErr: Error {}

struct EmptyToken: ~Copyable {
    deinit {
        print("empty-deinit")
    }

    consuming func alwaysDiscard() {
        print("empty-always")
        discard self
    }

    consuming func branchConsume(drop: Bool) {
        if drop {
            print("empty-branch-discard")
            discard self
        } else {
            print("empty-branch-consume")
            _ = consume self
        }
    }

    consuming func earlyExit(drop: Bool) {
        if drop {
            print("empty-early-discard")
            discard self
            return
        }
        print("empty-early-consume")
        _ = consume self
    }

    consuming func switchBranch(mode: Int) {
        switch mode {
        case 0:
            print("empty-switch-discard")
            discard self
        default:
            print("empty-switch-consume")
            _ = consume self
        }
    }
}

struct Counter: ~Copyable {
    let id: Int

    deinit {
        print("counter-deinit \(id)")
    }

    consuming func finish() {
        print("counter-finish \(id)")
    }

    consuming func branchConsume(drop: Bool) {
        if drop {
            print("counter-discard \(id)")
            discard self
        } else {
            print("counter-consume \(id)")
            _ = consume self
        }
    }

    consuming func branchCall(drop: Bool) {
        if drop {
            print("counter-call-discard \(id)")
            discard self
        } else {
            print("counter-call-other \(id)")
            finish()
        }
    }

    consuming func branchReturn(drop: Bool) -> Counter? {
        if drop {
            print("counter-ret-discard \(id)")
            discard self
            return nil
        } else {
            print("counter-ret-keep \(id)")
            return self
        }
    }

    consuming func branchNested(a: Bool, b: Bool) {
        if a {
            if b {
                print("counter-nested-discard \(id)")
                discard self
            } else {
                print("counter-nested-consume \(id)")
                _ = consume self
            }
        } else {
            print("counter-nested-finish \(id)")
            finish()
        }
    }

    consuming func branchThrow(drop: Bool) throws {
        if drop {
            print("counter-throw-discard \(id)")
            discard self
        } else {
            print("counter-throw-err \(id)")
            _ = consume self
            throw FlowErr()
        }
    }

    consuming func bothDiscard(drop: Bool) {
        if drop {
            print("counter-both-a \(id)")
            discard self
        } else {
            print("counter-both-b \(id)")
            discard self
        }
    }
}

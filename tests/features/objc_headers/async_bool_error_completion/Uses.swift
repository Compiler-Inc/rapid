import Foundation

func run() async {
    let f = AsyncBoolFlag()
    do {
        try await f.checkFalse(true, withNilError: false)
        print("false-ok")
    } catch {
        print("unexpected", error)
    }
    do {
        try await f.checkFalse(false, withNilError: false)
        print("unexpected-pass")
    } catch {
        print("false-err", (error as NSError).code)
    }
    do {
        try await f.checkTrue(false, withNilError: false)
        print("true-ok")
    } catch {
        print("unexpected", error)
    }
    do {
        try await f.checkTrue(true, withNilError: false)
        print("unexpected-true-pass")
    } catch {
        print("true-err", (error as NSError).code)
    }
    do {
        try await f.checkZeroIndex(true)
        print("zero-ok")
    } catch {
        print("unexpected", error)
    }
    do {
        try await f.checkZeroIndex(false)
        print("unexpected-zero-pass")
    } catch {
        print("zero-err", (error as NSError).code)
    }
}

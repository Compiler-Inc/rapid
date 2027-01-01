import Foundation

enum Mode {
    case alpha
    case beta
}

enum Command {
    case run
    case stop
}

@objc protocol EditActions {
    @objc optional func choose(_ sender: Any?)
    @objc optional var tag: Int { get set }
}

@objc protocol Runner {
    func invoke(_ key: Selector!) -> Unmanaged<AnyObject>?
}

class ActionBase: NSObject, EditActions, Runner {
    func invoke(_ key: Selector!) -> Unmanaged<AnyObject>? {
        return nil
    }
}

class EnumActionSub: ActionBase {
    private var lastMode: Mode = .alpha
    private var lastCommand: Command = .run

    private func choose(_ item: Mode) {
        lastMode = item
    }

    private func invoke(_ command: Command) {
        lastCommand = command
    }

    func exercise() -> String {
        choose(.beta)
        invoke(.stop)
        return "\(lastMode == .beta)-\(lastCommand == .stop)"
    }
}

class WrongTypeSub: ActionBase {
    private var value: Int = 0
    var tag: String = "note"

    private func choose(_ item: Int) {
        value = item
    }

    func exercise() -> String {
        choose(7)
        return "\(value)-\(tag)"
    }
}

class ReadOnlyTagSub: ActionBase {
    var tag: Int { 9 }
}

class ExactMatchPrivateSub: ActionBase {
    var sawSender = false
    var tag: Int = 2

    private func choose(_ sender: Any?) {
        sawSender = sender != nil
    }
}

class ExactMatchInternalSub: ActionBase {
    var sawSender = false

    func choose(_ sender: Any?) {
        sawSender = sender != nil
    }
}

func runInheritedProtocolShape() {
    let chooseSel = NSSelectorFromString("choose:")
    let tagSel = NSSelectorFromString("tag")
    let setTagSel = NSSelectorFromString("setTag:")
    let invokeSel = NSSelectorFromString("invoke:")

    let enumSub = EnumActionSub()
    print(enumSub.exercise(), enumSub.responds(to: chooseSel), enumSub.responds(to: invokeSel))

    let wrongSub = WrongTypeSub()
    print(wrongSub.exercise(), wrongSub.responds(to: chooseSel), wrongSub.responds(to: tagSel))

    let roSub = ReadOnlyTagSub()
    print(roSub.tag, roSub.responds(to: tagSel), roSub.responds(to: setTagSel))

    let privSub = ExactMatchPrivateSub()
    print(privSub.responds(to: chooseSel), privSub.responds(to: tagSel), privSub.responds(to: setTagSel))
    if privSub.responds(to: chooseSel) {
        _ = privSub.perform(chooseSel, with: NSObject())
    }
    print(privSub.sawSender)

    let intSub = ExactMatchInternalSub()
    print(intSub.responds(to: chooseSel))
    if intSub.responds(to: chooseSel) {
        _ = intSub.perform(chooseSel, with: NSObject())
    }
    print(intSub.sawSender)
}

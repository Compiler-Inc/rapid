import AppKit

private let atFile = #selector(Target.tap(_:))

func show(_ list: [Selector]) { for one in list { say(NSStringFromSelector(one)) } }

@MainActor func useSelectors() {
    let low = Low(kind: 1)
    show(low.inside())
    show(Low.types())
    show([atFile, low.first, low.second])
    show([#selector(Target.other), #selector(getter: Target.name), #selector(setter: Target.name), #selector(Target.shared),
          #selector(getter: Target.one), #selector(Target.init(kind:)), #selector(Low.tap as (Low) -> () -> Void)])
    show([#selector(Deals.must), #selector(Deals.maybe(_:)), #selector(getter: Deals.ready)])
    show([#selector(NSObject.isEqual(_:)), #selector(getter: NSObjectProtocol.description), #selector(NSString.appending(_:)),
          #selector(getter: UserDefaults.standard), #selector(Timer.fire), #selector(NSView.init(frame:)),
          #selector(getter: NSView.isHidden), #selector(setter: NSView.isHidden), #selector(NSResponder.mouseDown(with:)),
          #selector(NSViewController.viewDidLoad)])
    _ = low.perform(#selector(Low.tap as (Low) -> () -> Void))
    _ = low.perform(#selector(Target.tap(_:)), with: nil)
    _ = low.perform(#selector(Target.other(_:)), with: nil)
    _ = low.perform(low.first, with: nil, with: nil)
    say(low.calls)
    say("\(low.responds(to: #selector(Target.fails))) \(low.responds(to: #selector(Timer.fire)))")
}

import SwiftUI

@MainActor func run() {
    let p = Panel(rootView: Label(text: "a"))
    p.open("me")
    _ = p.perform(#selector(Panel.open(_:)), with: "again")
    print(p.opened, p.rootView.text, NSStringFromClass(Panel.self))
    let s = SidePanel(side: "left")
    let q: Panel = s
    q.open(nil)
    print(s.fold(), s.fold(to: 4), s.responds(to: #selector(SidePanel.fold as (SidePanel) -> () -> Int)))
    print(s.perform(NSSelectorFromString("foldTo:"), with: nil) != nil, NSStringFromClass(SidePanel.self))
    s.setValue(9, forKey: "level")
    print(s.level, s.value(forKey: "level") as! Int, q is NSViewController, (q as? SidePanel)?.side ?? "none")
    print(NSClassFromString("NamedPanel") == SidePanel.self)
}

run()

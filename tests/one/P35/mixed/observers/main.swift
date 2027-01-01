import Foundation
let p = Plain(); p.a = 1; let q = ObjcObs(); q.a = 2; let r = DynObs(); r.a = 3; let t = DynText(); t.a = 4
let d = OverDyn(); d.a = 7; d.b = 8; let g = OverGet(); g.a = 9; say(g.a)
let h = OverHead(); h.cornerRadius = 4; h.cornerRadius += 1; let i = OverHeadGet(); i.isHidden = true; say(i.isHidden ? 1 : 0)
let n = OverName(); n.name = "a"; n.name = "b"; weak(WeakDyn(), WeakDyn()); let w = WeakDyn(); weak(w, w)
ClassVar.level += 1; say(ClassVar.level); let s = Subs(); s[3] += 1; let x = Swapped(); x.more += 4; say(x.more)
let below = made(Below.self); say(named(below)); say(named(HasName(title: nil))); say(fall(1)); say(fall(-1)); byes()
let kvo = DynObs(); let token = kvo.observe(\.a, options: [.new]) { o, c in say(c.newValue ?? -1) }; kvo.a = 12; token.invalidate(); kvo.a = 13
let keyed = DynBase(); keyed.setValue(8, forKey: "a"); say(keyed.a); say(keyed.value(forKey: "b") as! Int)

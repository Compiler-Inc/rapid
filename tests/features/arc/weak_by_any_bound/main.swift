let owner = Owner()
let texts = [byProtocol(owner.wheel!), byDeepProtocol(owner.wheel!), byWhere(owner.wheel!), owner.wheel!.later(),
             owner.wheel!.ownLater(), boxes(owner.wheel!, owner.wheel!)]
let sizes = [bySuperclass(owner.wheel!), owner.wheel!.sizeLater()]
owner.wheel!.size = 5
print(texts.map { $0() }, sizes.map { $0() })
owner.wheel = nil
print(texts.map { $0() }, sizes.map { $0() })
var label: Label? = Label()
let marks = [markLater(label!), markCaptured(label!)]
print(marks.map { $0() })
label = nil
print(marks.map { $0() })

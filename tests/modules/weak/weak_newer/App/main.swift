import Lib
func go() { print(old()); if #available(macOS 27.0, *) { print(fresh(), Fresh().f(), FreshC().f(), Old().late()) } else { print("no") } }
go()

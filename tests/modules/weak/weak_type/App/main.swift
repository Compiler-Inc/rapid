import Lib
func go() { print(old()); if #available(macOS 28.0, *) { print(Ghost().f(), Old().late()) } else { print("older") } }
go()

import Lib
func go() { print(old()); if #available(macOS 28.0, *) { print(ghost()) } else { print("older") } }
go()

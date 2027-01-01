import Foundation

print(code("/none/such"))
print(own(.one), own(.two), own(nil))
print(plain { throw Trouble.one }, plain {})
print(try some { throw CocoaError(.fileNoSuchFile) })
do { print(try some { throw Trouble.two }) } catch { print("on", error) }
print(closures())

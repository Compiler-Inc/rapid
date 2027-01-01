import Foundation

let session = ManagedSession()
let err = NSError(domain: "net", code: 5, userInfo: nil)
print("no-observer", session.handleFailure(err))

let silent = SilentObserver()
session.observer = silent
print("silent", session.handleFailure(err))

let revising = RevisingObserver()
session.observer = revising
print("revising", session.handleFailure(err))

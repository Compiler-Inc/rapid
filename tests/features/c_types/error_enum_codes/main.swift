import Foundation
print(kind(-999), kind(-1001), kind(-1009), kind(4), kind(7))
print(isCancelled(NSError(domain: "d", code: -999)), isCancelled(NSError(domain: "d", code: 1)))
print(raw(first()), raw(.webContentProcessTerminated), back(3).map(raw) ?? -1, same(.webViewInvalidated), same(first()))
print(style(true).rawValue, style(true) == .push, style(false).rawValue)

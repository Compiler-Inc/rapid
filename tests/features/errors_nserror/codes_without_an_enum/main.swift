import Foundation

print(isNoFailure(URLError(.cancelled)), isNoFailure(URLError(.timedOut)), isNoFailure(NSError(domain: "mine", code: -999)))
for code in [-999, -1001, -1009, -1, 7] { print(code, words(code)) }

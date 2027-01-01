print(joinPaths(["a", "b"], ["c"], "d"))
print(joinPaths(["a"], ["b"], nil))
print(appendOptional(["x"], [nil, "y"]).map { $0 ?? "-" }.joined(separator: ","))
print(prependOptional([nil, "p"], ["q"]).map { $0 ?? "-" }.joined(separator: ","))

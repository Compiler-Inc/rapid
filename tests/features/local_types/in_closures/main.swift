let all: [any Named] = [inClosure(), inClosureInClosure(), inLocalFunction(), stored] + nested()
for one in all { print(one.name(), type(of: one)) }
print(holding())

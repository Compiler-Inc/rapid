for line in await named() + closures() + generic() { print(line) }
for line in await Desk().run() { print(line) }
print(await freed())
print(await Clerk().work())
print(await many())

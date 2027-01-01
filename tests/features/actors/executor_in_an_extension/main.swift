let desk = Desk()
print(await desk.add(), await onMain(desk))
let own = Own()
print(await own.unownedExecutor(4), await own.away())

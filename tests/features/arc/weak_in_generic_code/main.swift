let purse = Purse()
let weakly = purse.coin!.weakly()
let alive = whileAlive(purse.coin!) { print("sees", $0.count) }
purse.both.item = purse.coin
let copies = [purse.both, Both(), purse.both]
print(weakly(), purse.coin!.unownedly()(), alive())
print(labels(copies))
purse.coin = nil
print(weakly(), alive())
print(labels(copies))

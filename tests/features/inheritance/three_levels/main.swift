print(feed(Creature(legs: 6, energy: -2), times: 3))
let robin = Bird(wingspan: 14)
print(feed(robin, times: 2), glideLength(robin))
let penguin = Penguin(colony: "south bay")
print(feed(penguin, times: 2), glideLength(penguin))
penguin.swims = false
print(penguin.card(), penguin.legs, penguin.wingspan, penguin.colony)

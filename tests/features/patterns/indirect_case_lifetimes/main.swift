print("unnamed"); unnamedValues()
print("cast"); castValues()
print("early", leaveEarly())
var made = 0
print("generic"); genericValues { () -> Tracked in made += 1; return Tracked(made) }
print("while"); roundsOfWhile()
print("for"); roundsOfFor()
print("shared"); sharedBox()
print("shapes"); shapesOfRounds()

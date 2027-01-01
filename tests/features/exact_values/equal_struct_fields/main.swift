let sharp = Corner(round: false, size: 1.5)
print(sameCorner(sharp, sharp), sameCorner(sharp, Corner(round: true, size: 1.5)), sameCorner(sharp, Corner(round: false, size: 2.5)))
let four = Shape(sides: 4, corner: sharp)
print(otherShape(four, four), otherShape(four, Shape(sides: 3, corner: sharp)), otherShape(four, Shape(sides: 4, corner: Corner(round: true, size: 1.5))))

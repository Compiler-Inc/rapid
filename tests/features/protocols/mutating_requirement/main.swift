var hopper: any Walker = Rabbit()
let start = hopper
advance(&hopper, steps: 3)
print(hopper.position, start.position)
print(leap(hopper, by: 8))
print(hopper.position)

let shell = Snail()
var crawler: any Walker = shell
advance(&crawler, steps: 5)
print(crawler.position, shell.position)
print(leap(crawler, by: 8))
print(shell.position)

var rabbit = Rabbit(energy: 9.25)
rabbit.step()
print(rabbit.jump(by: -6), rabbit.position, rabbit.energy, rabbit.trail)

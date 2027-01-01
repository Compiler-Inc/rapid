import Foundation

let robot = Robot()
let remote = Remote(target: robot)
print(remote.press(Remote.forward), remote.press(Remote.forward), robot.position)
_ = robot.perform(Remote.say, with: "hello")
_ = robot.perform(Remote.jump, with: NSNumber(value: -30), with: "down")
print(remote.ask(Remote.name) ?? "none")
print(remote.press(NSSelectorFromString("hidden")), remote.press(NSSelectorFromString("fly")))
robot.hidden()
print(robot.log)
print(NSStringFromSelector(Remote.say), NSStringFromSelector(Remote.jump), NSStringFromSelector(Remote.name))

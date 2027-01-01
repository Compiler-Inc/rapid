let guide = Guide(nickname: "mo", badge: 41, senior: true)
let trainee = Guide(nickname: "al", badge: 63, senior: false)
let robot = Robot(badge: 17)
print(checkIn("ines", with: guide))
print(checkIn("ines", with: trainee))
print(checkIn("ines", with: robot))
print(checkIn("omar", with: robot))
print(badgeOnly(guide), badgeOnly(robot))
if let host = lowest([guide, robot, trainee]) {
    print(host.badge, host.greet("last"))
}
print(lowest([]) == nil, robot.uses)

import Foundation

let planet = Planet(name: "ochre", moonCount: 14, mass: 2.75, ringed: true)
let editor = Editor(object: planet)
for key in ["name", "moonCount", "mass", "ringed", "moon", "radius"] {
    print(key, editor.text(key))
}
editor.apply([("name", "teal"), ("moonCount", -3), ("mass", 0.125), ("ringed", false), ("radius", 6.5), ("moon", Moon(title: "pebble"))])
print(planet.name, planet.moonCount, planet.mass, planet.ringed, planet.radius, planet.writes)
print(moonTitle(of: planet) ?? "none", editor.text("moon"))
planet.setValue("rock", forKeyPath: "moon.title")
print(planet.moon?.title ?? "none", planet.moon?.secret ?? 0)
print(editor.has("mass"), Editor(object: planet.moon!).has("title"), Editor(object: planet.moon!).has("secret"))
editor.apply([("moon", nil)])
print(moonTitle(of: planet) == nil)

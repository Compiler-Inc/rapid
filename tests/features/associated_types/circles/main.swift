func shown<S: Scene>(_ scene: S) -> String { scene.draw(0) }
print(shown(Word(text: "a")), shown(Page(title: "t")), shown(Two(a: Page(title: "u"), b: Word(text: "w"))))
print(size(Link()), about(Knot()), steps(End(), 3), steps(Link(), 2))

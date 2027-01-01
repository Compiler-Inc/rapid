for widget in build([Widget.self, Slider.self, Knob.self], startingAt: 5) {
    print(widget.describe(), "->", widget.clone().describe())
}
let slider = Slider(position: -3.5)
print(slider.describe())
print(slider.clone().position, slider.clone().clone().id)
let knob = Knob(id: 90)
knob.turns = -4
print(knob.describe(), knob.clone().turns)

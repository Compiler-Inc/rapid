print(use(Checked.self), use(Plain.self))
#if !swift(>=6)
let shown: any Shown = Drawing()
print(await shown.show())
print(useElsewhere(Plain.self), useElsewhere(Checked.self))
#endif

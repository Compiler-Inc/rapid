print(entriesEqual([(target: "a", deps: ["b", "c"])], [(target: "a", deps: ["b", "c"])]))
print(entriesEqual([(target: "a", deps: ["b"])], [(target: "a", deps: ["c"])]))
print(entriesEqual([(target: "a", deps: [])], [(target: "a", deps: [])]))

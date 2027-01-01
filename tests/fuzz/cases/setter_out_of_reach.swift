// fuzz: error
func set() { updates = 3 }
func add() { updates += 3 }
//// b.swift
nonisolated(unsafe) private(set) var updates = 0

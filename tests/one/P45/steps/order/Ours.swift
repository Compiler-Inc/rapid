func f0() throws { var x: Quad = makeQuad(); eat(x.c); if cond() { return } else { step(); }; end(); }
func f1() throws { var x: Quad = makeQuad(); if cond() { eat(x.a); eat(x.c); } else { try may(); }; end(); }
func f2() throws { var x: Outer = makeOuter(); if cond() { eat(x.q.b); eat(x.z); } else { if cond() { return } else { }; }; end(); }
func f3() throws { var x: Outer = makeOuter(); if cond() { eat(x.q.b); eat(x.z); } else { if cond() { step(); return } else { }; }; end(); }
func f4() throws { var x: Outer = makeOuter(); if cond() { eat(x.q.b); eat(x.q.d); } else { eat(x.q.a); try may(); }; end(); }
func f5() throws { var x: Outer = makeOuter(); var y: Outer = makeOuter(); if cond() { eat(x.q.b); eat(x.z); eat(y.q.a); eat(y.q.c); } else { }; end(); }
func f6() throws { var x: Outer = makeOuter(); if cond() { eat(x.q.b); } else { try may(); }; end(); }
func f7() throws { var x: Obj = makeObj(); if cond() { eat(consume x); } else { step(); }; end(); }
func f8() throws { var x: Obj = makeObj(); var y: Obj = makeObj(); if cond() { eat(consume x); eat(consume y); } else { }; end(); }
func f9() throws { var x: Obj = makeObj(); var y: Obj = makeObj(); if cond() { eat(consume x); eat(consume y); } else { step(); }; end(); }
func f10() throws { var x: Obj = makeObj(); var y: Obj = makeObj(); if cond() { eat(consume x); } else { eat(consume y); }; end(); }
func f11() throws { var x: Obj = makeObj(); if cond() { eat(consume x); } else { step(); step(); if cond() { step(); } else { }; }; end(); }
func f12() throws { var x: Solo = makeSolo(); var y: Solo = makeSolo(); if cond() { eat(x); eat(y); } else { }; end(); }
func f13() throws { var x: Solo = makeSolo(); if cond() { eat(x); } else { step(); }; end(); }
func p0(_ a: consuming Obj, _ b: consuming Obj) { if cond() { eat(consume a); eat(consume b) } else { step() }; end() }
func p1(_ a: consuming Obj, _ b: consuming Obj) { if cond() { eat(consume a); eat(consume b) }; end() }
func p2(_ a: consuming Obj, _ b: consuming Obj) { if cond() { eat(consume a); eat(consume b); return }; step(); end() }
func p3(_ p: Obj, _ q: Obj) { let a = makeObj(); let b = makeObj(); if cond() { eat(consume a); eat(consume b) }; end() }
func p4(_ p: Obj, _ q: Obj) { let a: Obj; let b: Obj; a = makeObj(); b = makeObj(); if cond() { eat(consume a); eat(consume b) } else { step() }; end() }
func p5(_ p: Obj, _ q: Obj) { var a = makeObj(); if cond() { eat(consume a) } else { look(p) }; end() }
func p8(_ p: Obj, _ q: Obj) { var a = makeObj(); if cond() { eat(consume a) } else { look(a) }; end() }
func p9(_ p: Obj, _ q: Obj) { var a = makeObj(); if cond() { eat(consume a) } else { if cond() { step() } else { end() } }; end() }
func p10(_ p: Obj, _ q: Obj) { var a = makeObj(); if cond() { eat(consume a) } else { while cond() { step() } }; end() }
func p12(_ p: Obj, _ q: Obj) { var a = makeObj(); if cond() { eat(consume a); return }; if cond() { step(); return }; end() }
func p13(_ p: Obj, _ q: Obj) { var a = makeObj(); let s = makeSolo(); if cond() { eat(consume a); eat(s) } else { step() }; end() }
func q0() throws { var x = makeOuter(); var a = makeObj(); var s = makeSolo(); if cond() { eat(consume a); eat(s) } else { step() }; end() }
func q1() throws { var x = makeOuter(); var s = makeSolo(); var a = makeObj(); if cond() { eat(consume a); eat(s) } else { step() }; end() }
func q2() throws { var x = makeOuter(); var a = makeObj(); let s = makeSolo(); if cond() { eat(consume a); eat(s) } else { }; end() }
func q3() throws { var x = makeOuter(); var a = makeObj(); let b = makeObj(); if cond() { eat(consume a); eat(consume b) } else { step() }; end() }
func q4() throws { var x = makeOuter(); var a = makeObj(); let b = makeObj(); if cond() { eat(consume a); eat(consume b) } else { }; end() }
func q5() throws { var x = makeOuter(); let a = makeObj(); var b = makeObj(); if cond() { eat(consume a); eat(consume b) } else { step() }; end() }
func q6() throws { var x = makeOuter(); let a = makeObj(); var b = makeObj(); if cond() { eat(consume a); eat(consume b) } else { }; end() }

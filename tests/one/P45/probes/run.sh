# Runs the shapes of shapes.in for each kind of variable: when does stock destroy what was moved out on some paths only?
gen() { sed -e "s/LET x/$2 x/g" -e "s/LET y/$2 y/g" -e "s/TAKE/$3/g" -e "s/USE/$4/g" -e "s/MAKE/$5/g" shapes.in > $1.swift
  shift 5; swiftc -swift-version 6 -Onone "$@" -target arm64-apple-macosx15.0 -o $NAME.x $NAME.swift 2> $NAME.err; grep error: $NAME.err | head -5; ./$NAME.x > $NAME.out; }
NAME=nclet;   gen $NAME let '_ = consume x' 'x.look()' V -DNC
NAME=ncvar;   gen $NAME var '_ = consume x' 'x.look()' V -DNC -DVAR
NAME=reflet;  gen $NAME let '_ = consume x' 'x.look()' V
NAME=refvar;  gen $NAME var '_ = consume x' 'x.look()' V -DVAR
NAME=pairvar; gen $NAME var '_ = consume x.a' 'x.b.look()' V -DPAIR

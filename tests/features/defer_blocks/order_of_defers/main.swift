let trace = Trace()
nested(trace)
print(early(trace, -4), early(trace, 80), early(trace, 5))
print(loop(trace, [2, 0, -7, 60, 9, 11]))
conditional(trace, true)
conditional(trace, false)
for line in trace.lines {
    print(line)
}

// Thin compatibility wrapper; individual benchmark sources live in benchmarks/cases/.
return loadfile("benchmarks/harnesses/sqgi_runner.nut").acall([this].extend(vargv))

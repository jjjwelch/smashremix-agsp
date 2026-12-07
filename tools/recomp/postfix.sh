#!/bin/bash
# writes to $zero (data words decoded as code) are not valid C lvalues: evaluate and drop
cd "$1" && sed -i -E 's/^    0 = (.*);$/    (void)(\1);/' funcs_*.c
